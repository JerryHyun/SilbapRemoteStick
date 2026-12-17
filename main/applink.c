#include "applink.h"
#include <string.h>
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/message_buffer.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "fsops.h"
#include "lcd_ui.h"
#include "led.h"
#include "nvs.h"
#include "proto_cmd.h"
#include "refresh.h"
#include "sdcard.h"
#include "stick_id.h"
#include "store_fs.h"
#include "applink_dev.h"

static const char *TAG = "applink";

#define NVS_NS        "applink"
#define MSG_MAX       (1 + 1 + PF_HDR + PF_MAX_BODY + 64)
#define QUEUE_BYTES   (20 * 1024)        /* about two BLE windows of data writes, or Wi-Fi chunks */
#define SCREEN_MS     200u

enum { M_UP, M_DOWN, M_AUTH, M_CMD, M_DATA };

typedef struct { al_send_fn send; uint16_t mtu; bool authed; uint8_t peer[7]; } up_msg_t;

static MessageBufferHandle_t s_q;
static SemaphoreHandle_t s_mx;            /* window + bonds */
static pw_t s_win;
static bond_table_t s_bonds;
static pc_store_t s_store;
static store_fs_cfg_t s_cfg;
static char s_id[STICK_ID_LEN + 1], s_name[PC_NAME_MAX + 1];
static uint8_t s_colour;
static uint32_t s_identify_until;
static uint8_t s_ble_peer[AL_LINKS][7];

static struct { bool up; al_send_fn send; pc_link_t l; } s_links[AL_LINKS];

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

pc_store_t *applink_store(void) { return &s_store; }

/* ---- bonds in NVS (one blob; app keys included, so never logged) ---- */
static void bonds_save(void) {
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_blob(h, "bonds", &s_bonds, sizeof s_bonds);
    nvs_commit(h);
    nvs_close(h);
}
static void bonds_load(void) {
    nvs_handle_t h;
    size_t sz = sizeof s_bonds;
    bt_init(&s_bonds);
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return;
    if (nvs_get_blob(h, "bonds", &s_bonds, &sz) != ESP_OK || sz != sizeof s_bonds) bt_init(&s_bonds);
    sz = sizeof s_name;
    if (nvs_get_str(h, "name", s_name, &sz) != ESP_OK) s_name[0] = 0;
    nvs_close(h);
}

/* ---- window and bonds, shared with the BLE glue ---- */
void applink_window_open(void) {
    xSemaphoreTake(s_mx, portMAX_DELAY);
    pw_open(&s_win, now_ms());
    xSemaphoreGive(s_mx);
    ESP_LOGI(TAG, "pairing window open (5 min)");
}
bool applink_window_is_open(void) {
    xSemaphoreTake(s_mx, portMAX_DELAY);
    bool o = pw_is_open(&s_win);
    xSemaphoreGive(s_mx);
    return o;
}
bool applink_passkey_start(uint32_t *passkey) {
    xSemaphoreTake(s_mx, portMAX_DELAY);
    bool ok = pw_passkey_start(&s_win, now_ms(), esp_random());
    if (ok) *passkey = s_win.passkey;
    bond_t ev; bool did = false;
    if (ok && bt_count(&s_bonds) >= PAIR_MAX_BONDS) {     /* evict before NimBLE's own store fills (6.2) */
        int lru = 0;
        for (int i = 1; i < PAIR_MAX_BONDS; i++) if (s_bonds.b[i].last_used < s_bonds.b[lru].last_used) lru = i;
        ev = s_bonds.b[lru];
        did = true;
        bt_remove(&s_bonds, ev.addr);
        bonds_save();
    }
    xSemaphoreGive(s_mx);
    if (did) applink_dev_unpair(ev.addr);
    return ok;
}
void applink_passkey_result(bool ok, bool wrong, const uint8_t peer[7], const char *platform) {
    xSemaphoreTake(s_mx, portMAX_DELAY);
    if (ok && peer) {
        bond_t ev; bool did;
        bt_add(&s_bonds, peer, platform, &ev, &did);
        bonds_save();
    }
    pw_passkey_result(&s_win, now_ms(), ok, wrong);
    xSemaphoreGive(s_mx);
    ESP_LOGI(TAG, "pairing %s", ok ? "done" : wrong ? "wrong passkey" : "ended");
}
bool applink_bonded(const uint8_t peer[7]) {
    xSemaphoreTake(s_mx, portMAX_DELAY);
    bool b = bt_touch(&s_bonds, peer) >= 0;
    xSemaphoreGive(s_mx);
    return b;
}
int applink_bond_count(void) {
    xSemaphoreTake(s_mx, portMAX_DELAY);
    int n = bt_count(&s_bonds);
    xSemaphoreGive(s_mx);
    return n;
}
bool applink_app_key(const uint8_t peer[7], uint8_t key[32]) {
    xSemaphoreTake(s_mx, portMAX_DELAY);
    int i = bt_find(&s_bonds, peer);
    bool ok = i >= 0 && s_bonds.b[i].has_key;
    if (ok) memcpy(key, s_bonds.b[i].app_key, 32);
    xSemaphoreGive(s_mx);
    return ok;
}
bool applink_app_key_at(int i, uint8_t peer[7], uint8_t key[32]) {
    if (i < 0 || i >= PAIR_MAX_BONDS) return false;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    bool ok = s_bonds.b[i].used && s_bonds.b[i].has_key;
    if (ok) { memcpy(peer, s_bonds.b[i].addr, 7); memcpy(key, s_bonds.b[i].app_key, 32); }
    xSemaphoreGive(s_mx);
    return ok;
}
void applink_factory_reset(void) {
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) { nvs_erase_all(h); nvs_commit(h); nvs_close(h); }
    applink_dev_unpair_all();
}

/* ---- device services the protocol reaches (pc_store_t device part) ---- */
static bool svc_window_open(void *c) { (void)c; return applink_window_is_open(); }
static void svc_identify(void *c) { (void)c; s_identify_until = now_ms() + 3000; }
static proto_result_t svc_set_name(void *c, const char *name) {
    (void)c;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return PR_INTERNAL;
    esp_err_t e = nvs_set_str(h, "name", name);
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    if (e != ESP_OK) return PR_INTERNAL;
    strncpy(s_name, name, PC_NAME_MAX);
    s_name[PC_NAME_MAX] = 0;
    return PR_OK;
}
static uint16_t svc_open_pairing(void *c) {
    (void)c;
    applink_window_open();
    xSemaphoreTake(s_mx, portMAX_DELAY);
    uint16_t s = (uint16_t)pw_seconds_left(&s_win, now_ms());
    xSemaphoreGive(s_mx);
    return s;
}
static proto_result_t svc_forget_me(void *c, void *peer) {
    (void)c;
    if (!peer) return PR_NOT_FOUND;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    bool had = bt_remove(&s_bonds, peer);
    if (had) bonds_save();
    xSemaphoreGive(s_mx);
    if (had) applink_dev_unpair(peer);         /* the BLE glue drops the bond after the response went out */
    return had ? PR_OK : PR_NOT_FOUND;
}
static proto_result_t svc_forget_all(void *c) {
    (void)c;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    bt_clear(&s_bonds);
    bonds_save();
    xSemaphoreGive(s_mx);
    applink_dev_unpair_all();
    applink_window_open();
    return PR_OK;
}
static proto_result_t svc_app_key(void *c, void *peer, const uint8_t key[32]) {
    (void)c;
    uint8_t usb_addr[7];
    bond_t ev; bool did = false;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    if (!peer) {
        /* USB setup channel (inside the window only, pc_handle): no BLE bond to attach the key to, so the key gets
         * a bond entry of its own, address type 0xFF + 6 random bytes, platform "USB" (design 5.7). */
        usb_addr[0] = 0xFF;
        esp_fill_random(usb_addr + 1, 6);
        bt_add(&s_bonds, usb_addr, "USB", &ev, &did);
        peer = usb_addr;
    }
    int i = bt_find(&s_bonds, peer);
    if (i >= 0) { memcpy(s_bonds.b[i].app_key, key, 32); s_bonds.b[i].has_key = true; bonds_save(); }
    xSemaphoreGive(s_mx);
    if (did && ev.addr[0] != 0xFF) applink_dev_unpair(ev.addr);   /* the LRU bond that made room */
    return i >= 0 ? PR_OK : PR_NOT_PAIRED;
}
static uint8_t svc_bond_count(void *c) { (void)c; return (uint8_t)applink_bond_count(); }

static void lk(void) { sdcard_lock(); }
static void ul(void) { sdcard_unlock(); }
static uint64_t total_bytes(void) { const card_vol_t *v = sdcard_volume(); return v ? (uint64_t)v->sectors * 512u : 0; }
static uint64_t free_bytes(void) { return applink_dev_free_bytes(); }

/* ---- the task ---- */
static void link_up(int k, const up_msg_t *m) {
    if (k < 0 || k >= AL_LINKS) return;
    if (s_links[k].up) pc_link_end(&s_store, &s_links[k].l);
    s_links[k].up = true;
    s_links[k].send = m->send;
    pc_link_init(&s_links[k].l, m->authed, m->mtu);
    memcpy(s_ble_peer[k], m->peer, 7);
    s_links[k].l.peer = s_ble_peer[k];
    s_links[k].l.kind = k == AL_LINK_USB ? PC_LINK_USB : k == AL_LINK_WIFI ? PC_LINK_WIFI : PC_LINK_BLE;
}
static void link_down(int k) {
    if (k < 0 || k >= AL_LINKS || !s_links[k].up) return;
    pc_link_end(&s_store, &s_links[k].l);       /* an open transfer is aborted: temp deleted, disk given back */
    s_links[k].up = false;
}
static void notify_ack(int k) {
    uint8_t f[PF_HDR + 6];
    f[PF_HDR] = PC_NOTIFY_SEND_ACK;
    f[PF_HDR + 1] = s_links[k].l.x.id;
    uint32_t have = s_links[k].l.x.have;
    for (int i = 0; i < 4; i++) f[PF_HDR + 2 + i] = (uint8_t)(have >> (8 * i));
    pf_encode_hdr(f, sizeof f, PF_OP_NOTIFY, 0, 0, 0, 6);
    s_links[k].send(k, f, sizeof f);
}

static void screen(uint32_t now) {
    static uint32_t last;
    if (now - last < SCREEN_MS) return;
    last = now;
    lcd_view_t v;
    memset(&v, 0, sizeof v);
    bool show = false;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    pw_tick(&s_win, now);
    pw_t w = s_win;
    xSemaphoreGive(s_mx);
    snprintf(v.ip, sizeof v.ip, "ID %s", s_id);
    v.bars = -1;
    if (now < s_identify_until) {
        snprintf(v.ssid, sizeof v.ssid, "%s", s_name[0] ? s_name : s_id);
        snprintf(v.notice, sizeof v.notice, "Here");
        show = true;
    } else if (w.st == PW_PASSKEY) {
        snprintf(v.ssid, sizeof v.ssid, "%06lu", (unsigned long)w.passkey);
        snprintf(v.notice, sizeof v.notice, "Passkey");
        show = true;
    } else if (w.st == PW_OPEN) {
        uint32_t s = pw_seconds_left(&w, now);
        snprintf(v.ssid, sizeof v.ssid, "%lu:%02lu", (unsigned long)(s / 60), (unsigned long)(s % 60));
        snprintf(v.notice, sizeof v.notice, "Pairing");
        show = true;
    } else if (w.st == PW_LOCKED) {
        snprintf(v.notice, sizeof v.notice, "Locked");
        show = true;
    }
    for (int k = 0; k < AL_LINKS && !show; k++) {
        if (s_links[k].up && s_links[k].l.x.state == XS_RECEIVING) {
            snprintf(v.ssid, sizeof v.ssid, "%u%%", (unsigned)xfer_percent(&s_links[k].l.x));
            snprintf(v.notice, sizeof v.notice, "Receiving");   /* the disk is away from the machine (5.8) */
            show = true;
        }
    }
    if (show) lcd_ui_publish(&v);
    static bool was;
    if (show != was) { if (show) led_set(0, 0, 255); else refresh_led_reset(); was = show; }
}

static void task(void *arg) {
    (void)arg;
    static uint8_t m[MSG_MAX];
    static uint8_t out[PF_HDR + PF_MAX_BODY];
    for (;;) {
        size_t n = xMessageBufferReceive(s_q, m, sizeof m, pdMS_TO_TICKS(100));
        uint32_t now = now_ms();
        if (n >= 2) {
            int k = m[1];
            switch (m[0]) {
            case M_UP:   if (n == 2 + sizeof(up_msg_t)) { up_msg_t u; memcpy(&u, m + 2, sizeof u); link_up(k, &u); } break;
            case M_DOWN: link_down(k); break;
            case M_AUTH:
                if (k < AL_LINKS && s_links[k].up && n >= 12) {
                    s_links[k].l.authed = m[2] != 0;
                    memcpy(s_ble_peer[k], m + 3, 7);
                    uint16_t mtu = (uint16_t)(m[10] | m[11] << 8);
                    if (mtu) s_links[k].l.mtu_payload = mtu;
                }
                break;
            case M_CMD:
                if (k < AL_LINKS && s_links[k].up) {
                    size_t r = pc_handle(&s_store, &s_links[k].l, m + 2, n - 2, now, out, sizeof out);
                    if (r) s_links[k].send(k, out, r);
                }
                break;
            case M_DATA:
                if (k < AL_LINKS && s_links[k].up && pc_data(&s_store, &s_links[k].l, m + 2, n - 2, now)) notify_ack(k);
                break;
            default: break;
            }
        }
        for (int k = 0; k < AL_LINKS; k++) if (s_links[k].up) (void)pc_tick(&s_store, &s_links[k].l, now);
        s_store.card_state = applink_dev_card_state(); s_store.disk_kind = sdcard_internal() ? 2 : 0;
        screen(now);
    }
}

static bool post(uint8_t type, int link, const void *p, size_t n, uint32_t wait_ms) {
    uint8_t m[MSG_MAX];
    if (!s_q || n + 2 > sizeof m) return false;
    m[0] = type;
    m[1] = (uint8_t)link;
    if (n) memcpy(m + 2, p, n);
    return xMessageBufferSend(s_q, m, n + 2, pdMS_TO_TICKS(wait_ms)) == n + 2;
}
void applink_up(int link, al_send_fn send, uint16_t mtu, bool authed, const uint8_t peer[7]) {
    up_msg_t u = { .send = send, .mtu = mtu, .authed = authed };
    if (peer) memcpy(u.peer, peer, 7);
    post(M_UP, link, &u, sizeof u, 200);
}
void applink_auth(int link, bool authed, const uint8_t peer[7], uint16_t mtu_payload) {
    uint8_t b[10] = { authed };
    if (peer) memcpy(b + 1, peer, 7);
    b[8] = (uint8_t)mtu_payload;
    b[9] = (uint8_t)(mtu_payload >> 8);
    post(M_AUTH, link, b, sizeof b, 200);
}
void applink_down(int link) { post(M_DOWN, link, NULL, 0, 500); }
bool applink_cmd(int link, const uint8_t *f, size_t n, uint32_t wait_ms) { return post(M_CMD, link, f, n, wait_ms); }
bool applink_data(int link, const uint8_t *d, size_t n) { return post(M_DATA, link, d, n, 0); }

void applink_start(void) {
    s_mx = xSemaphoreCreateMutex();
    s_q = xMessageBufferCreate(QUEUE_BYTES);
    pw_init(&s_win);
    bonds_load();
    stick_id_get(s_id, &s_colour);
    s_cfg = (store_fs_cfg_t){ .root = "/sd", .lock = lk, .unlock = ul, .generation = refresh_generation,
                              .total_bytes = total_bytes, .free_bytes = free_bytes };
    store_fs_bind(&s_store, &s_cfg);
    s_store.fw_version = applink_dev_version();
    s_store.stick_id = s_id;
    s_store.name = s_name;
    s_store.colour = s_colour;
    s_store.window_open = svc_window_open;
    s_store.identify = svc_identify;
    s_store.set_name = svc_set_name;
    s_store.open_pairing = svc_open_pairing;
    s_store.forget_me = svc_forget_me;
    s_store.forget_all = svc_forget_all;
    s_store.app_key_set = svc_app_key;
    s_store.bond_count = svc_bond_count;
    applink_dev_services(&s_store);              /* Wi-Fi, card preparation: filled by their modules */
    s_store.card_state = applink_dev_card_state(); s_store.disk_kind = sdcard_internal() ? 2 : 0;
    if (bt_count(&s_bonds) == 0) applink_window_open();   /* a new stick starts paired-to-nobody and open (D7) */
    ESP_LOGI(TAG, "stick %s, colour %u, %d bonds", s_id, (unsigned)s_colour, bt_count(&s_bonds));
    xTaskCreatePinnedToCore(task, "applink", 6144, NULL, 5, NULL, 1);
}
