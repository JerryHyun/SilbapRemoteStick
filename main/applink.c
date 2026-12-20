/* The FreeRTOS shell of the app link (applink_core.c holds the state): one task owns every link's protocol state.
 * Two queues feed it. Control events (link up, down, authenticated) go through a small queue that never drops: a
 * lost DOWN plus a lost UP would otherwise leave a new connection with the previous one's authentication (review
 * I5). Commands and data writes go through a message buffer that may drop (a full buffer is the BLE flow control).
 * Every event carries the link's generation, stamped here when the transport posts it; the core drops stale ones.
 * The task drains the control queue before each command, so a link's UP is always handled before its commands. */
#include "applink.h"
#include "stack_mark.h"

#define APPLINK_STACK 8192                  /* tools/stack_gate.py TASKS["applink"] must match */
#include <stdio.h>
#include <string.h>
#include "applink_core.h"
#include "applink_dev.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/message_buffer.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lcd_ui.h"
#include "nvs.h"
#include "proto_cmd.h"
#include "refresh.h"
#include "sdcard.h"
#include "stick_id.h"
#include "store_fs.h"

static const char *TAG = "applink";

#define NVS_NS        "applink"
#define MSG_MAX       (1 + 1 + 4 + PF_HDR + PF_MAX_BODY + 64)
#define QUEUE_BYTES   (20 * 1024)        /* about two BLE windows of data writes, or Wi-Fi chunks */
#define CTL_DEPTH     16                 /* control events: 4 links x (up, auth, down) with room to spare */
#define SCREEN_MS     200u

enum { M_UP, M_DOWN, M_AUTH, M_CMD, M_DATA };

typedef struct {
    uint8_t type, link;
    uint32_t gen;
    al_send_fn send;
    uint16_t mtu;
    bool authed, has_peer;
    uint8_t peer[7];
} ctl_t;

static MessageBufferHandle_t s_q;
static QueueHandle_t s_ctl;
static SemaphoreHandle_t s_mx;            /* window + bonds (inside the core) */
static TaskHandle_t s_task;
static volatile bool s_end_req, s_ended;
static volatile uint8_t s_lost;           /* links whose control event could not be queued (I6), one bit each */  /* applink_end_all: asked, done (review-2 I3) */
static pc_store_t s_store;
static store_fs_cfg_t s_cfg;
static char s_id[STICK_ID_LEN + 1];
static uint8_t s_colour;
static uint32_t s_gen[AL_LINKS];          /* written only by the link's own transport task */

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

pc_store_t *applink_store(void) { return &s_store; }

/* ---- environment of the core ---- */
static void mx_lock(void) { xSemaphoreTake(s_mx, portMAX_DELAY); }
static void mx_unlock(void) { xSemaphoreGive(s_mx); }
static void fill_random(uint8_t *p, size_t n) { esp_fill_random(p, n); }
/* One blob, app keys included, so never logged. A failed write is logged: the bond would live in RAM only (M7). */
static void save_bonds(const bond_table_t *t) {
    nvs_handle_t h;
    esp_err_t e = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (e == ESP_OK) {
        e = nvs_set_blob(h, "bonds", t, sizeof *t);
        if (e == ESP_OK) e = nvs_commit(h);
        nvs_close(h);
    }
    if (e != ESP_OK) ESP_LOGE(TAG, "bonds not saved: %s", esp_err_to_name(e));
}
static bool save_name(const char *name) {
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t e = nvs_set_str(h, "name", name);
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e == ESP_OK;
}
/* The LCD's notices come from what happened (review-2 LCD wiring): the core reports a send's end; pairing outcomes come
 * from the BLE glue (ble_link.c), which knows a wrong code from a cancel. */
static void send_ended(bool ok) { lcd_ui_event(ok ? LE_DONE : LE_FAILED); }
static const alc_env_t ENV = {
    .now_ms = now_ms, .random32 = esp_random, .fill_random = fill_random, .lock = mx_lock, .unlock = mx_unlock,
    .save_bonds = save_bonds, .save_name = save_name, .unpair = applink_dev_unpair, .unpair_all = applink_dev_unpair_all,
    .close_link = applink_dev_close_link, .send_ended = send_ended,
};

/* ---- window and bonds, shared with the BLE glue ---- */
void applink_window_open(void) { alc_window_open(); ESP_LOGI(TAG, "pairing window open (5 min)"); }
void applink_window_close(void) { alc_window_close(); ESP_LOGI(TAG, "pairing window closed"); }
static volatile bool s_core_up;                  /* alc_init has run */
static bool s_boot_open;                         /* applink_boot_window()'s answer, for refresh.c before alc_init */
bool applink_boot_window(void) {
    static bond_table_t t;
    nvs_handle_t h;
    size_t sz = sizeof t;
    bt_init(&t);
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_blob(h, "bonds", &t, &sz) != ESP_OK || sz != sizeof t) bt_init(&t);
        nvs_close(h);
    }
    s_boot_open = bt_count(&t) == 0;             /* the same rule as alc_init */
    return s_boot_open;
}
/* refresh_start() runs before applink_start(): until then the core does not exist and the boot answer stands. */
bool applink_window_is_open(void) { return s_core_up ? alc_window_is_open() : s_boot_open; }
bool applink_passkey_start(uint32_t *passkey) { return alc_passkey_start(passkey); }
void applink_passkey_result(bool ok, const uint8_t peer[7], const char *platform) {
    alc_passkey_result(ok, peer, platform);
    ESP_LOGI(TAG, "pairing %s", ok ? "done" : "ended without a bond");
}
bool applink_make_room(const uint8_t newcomer[7], uint8_t victim[7]) { return alc_make_room(newcomer, victim); }
bool applink_bonded(const uint8_t peer[7]) { return alc_bonded(peer); }
int applink_bond_count(void) { return alc_bond_count(); }
bool applink_app_key_at(int i, uint8_t peer[7], uint8_t key[32]) { return alc_app_key_at(i, peer, key); }
void applink_factory_reset(void) {
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) { nvs_erase_all(h); nvs_commit(h); nvs_close(h); }
    alc_forget_everything();
    applink_dev_unpair_all();
}

static uint64_t total_bytes(void) { const card_vol_t *v = sdcard_volume(); return v ? (uint64_t)v->sectors * 512u : 0; }
static uint64_t free_bytes(void) { return applink_dev_free_bytes(); }

/* ---- the task ---- */
static void screen(uint32_t now) {
    static uint32_t last;
    if (now - last < SCREEN_MS) return;
    last = now;
    alc_view_t a;
    alc_view(&a);
    lcd_link_t l;
    memset(&l, 0, sizeof l);
    l.identify = a.identify;
    l.apps = a.apps;
    l.receiving = a.receiving;
    l.percent = a.percent;
    l.bonds = a.bonds;
    memcpy(l.rx_path, a.rx_path, sizeof l.rx_path);
    l.rx_have = a.rx_have;
    l.rx_size = a.rx_size;
    if (a.win.st == PW_PASSKEY) {
        l.pair = LS_PAIR_CODE;
        l.passkey = a.win.passkey;
        uint32_t used = (now - a.win.since) / 1000u;
        l.code_secs = used >= PAIR_PASSKEY_MS / 1000u ? 0 : (uint8_t)(PAIR_PASSKEY_MS / 1000u - used);
    } else if (a.win.st == PW_OPEN) {
        l.pair = LS_PAIR_OPEN;
        l.pair_secs = pw_seconds_left(&a.win, now);
    }
    lcd_ui_set_link(&l);

    static bool was_open;
    bool open = pw_is_open(&a.win);
    if (open != was_open) { was_open = open; applink_dev_adv_refresh(); }
}

static void control(const ctl_t *c) {
    switch (c->type) {
    case M_UP:   alc_up(c->link, c->gen, c->send, c->mtu, c->authed, c->has_peer ? c->peer : NULL); break;
    case M_DOWN: alc_down(c->link, c->gen); break;
    case M_AUTH: alc_auth(c->link, c->gen, c->authed, c->has_peer ? c->peer : NULL, c->mtu); break;
    default: break;
    }
}
static void drain_control(void) {
    ctl_t c;
    while (xQueueReceive(s_ctl, &c, 0) == pdTRUE) control(&c);
    for (int k = 0; k < AL_LINKS; k++) {
        if (!(s_lost & (1u << k))) continue;
        __atomic_fetch_and(&s_lost, (uint8_t)~(1u << k), __ATOMIC_SEQ_CST);
        ESP_LOGW(TAG, "link %d lost a control event: ending it", k);
        alc_lost(k);
        applink_dev_close_link(k, s_gen[k]);     /* the transport's newest connection too: the phone reconnects */
    }
}

static void task(void *arg) {
    (void)arg;
    static uint8_t m[MSG_MAX];
    for (;;) {
        if (s_end_req) {                         /* a restart is coming: end every link, then only idle */
            alc_end_all();
            s_ended = true;
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        drain_control();
        size_t n = xMessageBufferReceive(s_q, m, sizeof m, pdMS_TO_TICKS(100));
        if (n >= 6) {
            drain_control();                     /* the UP posted before this command is handled first */
            uint32_t gen = (uint32_t)m[2] | (uint32_t)m[3] << 8 | (uint32_t)m[4] << 16 | (uint32_t)m[5] << 24;
            if (m[0] == M_CMD) alc_cmd(m[1], gen, m + 6, n - 6);
            else if (m[0] == M_DATA) alc_data(m[1], gen, m + 6, n - 6);
        }
        alc_tick();
        if (n >= 6) stack_mark("after a command");   /* review-3 M1: a send's begin may run a recovery here */
        static uint32_t heap_ms;
        if (now_ms() - heap_ms > 60000u) {       /* review I17: the real margin, until it is measured on a device */
            heap_ms = now_ms();
            ESP_LOGI(TAG, "heap free %u, lowest %u", (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
                     (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT));
        }
        s_store.card_state = applink_dev_card_state();
        screen(now_ms());
    }
}

static bool post(uint8_t type, int link, const void *p, size_t n, uint32_t wait_ms) {
    /* One buffer per link, not on the caller's stack (the TinyUSB task has 4 KiB): each link has one producer task. */
    static uint8_t bufs[AL_LINKS][MSG_MAX];
    if (!s_q || link < 0 || link >= AL_LINKS || n + 6 > MSG_MAX) return false;
    uint8_t *m = bufs[link];
    uint32_t g = s_gen[link];
    m[0] = type;
    m[1] = (uint8_t)link;
    for (int i = 0; i < 4; i++) m[2 + i] = (uint8_t)(g >> (8 * i));
    if (n) memcpy(m + 6, p, n);
    return xMessageBufferSend(s_q, m, n + 6, pdMS_TO_TICKS(wait_ms)) == n + 6;
}
static void post_ctl(uint8_t type, int link, al_send_fn send, uint16_t mtu, bool authed, const uint8_t peer[7]) {
    if (!s_ctl || link < 0 || link >= AL_LINKS) return;
    ctl_t c = { .type = type, .link = (uint8_t)link, .gen = s_gen[link], .send = send, .mtu = mtu, .authed = authed,
                .has_peer = peer != NULL };
    if (peer) memcpy(c.peer, peer, 7);
    /* Never wait long (review-2 I6): the TinyUSB task (USB setup channel) must keep serving the machine's reads, so it
     * does not wait at all; NimBLE's host task waits at most 1 s. The queue only fills while the protocol task is held
     * by a long card operation; an event that does not fit marks the link lost, and the protocol task ends it. */
    if (xQueueSend(s_ctl, &c, pdMS_TO_TICKS(link == AL_LINK_USB ? 0 : 1000)) != pdTRUE)
        __atomic_fetch_or(&s_lost, (uint8_t)(1u << link), __ATOMIC_SEQ_CST);
}
uint32_t applink_up(int link, al_send_fn send, uint16_t mtu, bool authed, const uint8_t peer[7]) {
    if (link < 0 || link >= AL_LINKS) return 0;
    s_gen[link]++;                               /* a new connection on this slot: older queued events are stale */
    post_ctl(M_UP, link, send, mtu, authed, peer);
    return s_gen[link];
}
void applink_auth(int link, bool authed, const uint8_t peer[7], uint16_t mtu_payload) {
    post_ctl(M_AUTH, link, NULL, mtu_payload, authed, peer);
}
void applink_down(int link) { post_ctl(M_DOWN, link, NULL, 0, false, NULL); }
bool applink_cmd(int link, const uint8_t *f, size_t n, uint32_t wait_ms) { return post(M_CMD, link, f, n, wait_ms); }
bool applink_data(int link, const uint8_t *d, size_t n) { return post(M_DATA, link, d, n, 0); }

bool applink_end_all(uint32_t wait_ms) {
    if (!s_task) return true;
    if (xTaskGetCurrentTaskHandle() == s_task) { alc_end_all(); s_ended = true; return true; }
    s_end_req = true;
    for (uint32_t t = 0; !s_ended && t < wait_ms; t += 10) vTaskDelay(pdMS_TO_TICKS(10));
    return s_ended;
}

void applink_start(void) {
    s_mx = xSemaphoreCreateMutex();
    s_q = xMessageBufferCreate(QUEUE_BYTES);
    s_ctl = xQueueCreate(CTL_DEPTH, sizeof(ctl_t));
    static bond_table_t bonds;
    static char name[PC_NAME_MAX + 1];
    nvs_handle_t h;
    size_t sz = sizeof bonds;
    bt_init(&bonds);
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_blob(h, "bonds", &bonds, &sz) != ESP_OK || sz != sizeof bonds) bt_init(&bonds);
        sz = sizeof name;
        if (nvs_get_str(h, "name", name, &sz) != ESP_OK) name[0] = 0;
        nvs_close(h);
    }
    stick_id_get(s_id, &s_colour);
    s_cfg = (store_fs_cfg_t){ .root = "/sd", .lock = sdcard_lock, .unlock = sdcard_unlock,
                              .generation = refresh_generation, .total_bytes = total_bytes, .free_bytes = free_bytes };
    store_fs_bind(&s_store, &s_cfg);
    s_store.fw_version = applink_dev_version();
    s_store.stick_id = s_id;
    s_store.colour = s_colour;
    alc_init(&ENV, &s_store, &bonds, name);
    s_core_up = true;
    applink_dev_services(&s_store);              /* Wi-Fi, card preparation: filled by their modules */
    s_store.card_state = applink_dev_card_state();
    ESP_LOGI(TAG, "stick %s, colour %u, %d bonds", s_id, (unsigned)s_colour, alc_bond_count());
    /* 8 KiB: a command can run the file commit's recovery (fc_settle) under FatFs and the SD driver; the deepest
     * chain tools/stack_gate.py finds is ~4.1 KiB with the context frame, which 6 KiB held at 67 % (gate: 60 %). */
    xTaskCreatePinnedToCore(task, "applink", APPLINK_STACK, NULL, 5, &s_task, 1);
}
