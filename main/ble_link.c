#include "diag.h"
#include "ble_link.h"
#include <stdio.h>
#include <string.h>
#include "applink.h"
#include "ble_auth.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "lcd_ui.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "proto_cmd.h"
#include "proto_frame.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "stick_id.h"

void ble_store_config_init(void);           /* NimBLE's NVS bond store (store/config/ble_store_config.c) */

static const char *TAG = "ble";

/* protocol.md: service 6b5f0001-8a3c-4c1e-9d2b-5f7e3a1c0b00, characteristics ...0002 command (write),
 * ...0003 response (notify), ...0004 data (write without response), ...0005 pair (read, encrypted + authenticated).
 * BLE_UUID128_INIT takes the bytes reversed. */
#define UUID(n) BLE_UUID128_INIT(0x00, 0x0b, 0x1c, 0x3a, 0x7e, 0x5f, 0x2b, 0x9d, 0x1e, 0x4c, 0x3c, 0x8a, n, 0x00, 0x5f, 0x6b)
static const ble_uuid128_t SVC = UUID(0x01), CMD = UUID(0x02), RESP = UUID(0x03), DATA = UUID(0x04), PAIR = UUID(0x05);

#define MAX_CONN 2
#define MFG_ID   0xFFFF                      /* "no company": test/prototype id, see protocol.md */

static struct conn {
    bool used, pairing, authed;
    uint32_t gen;                            /* applink_up's generation for this connection (I5) */
    uint16_t handle, mtu;
    uint8_t peer[7];
    pf_join_t join;                          /* command writes joined into frames */
} s_c[MAX_CONN];
static uint16_t s_resp_handle;
static uint8_t s_own_addr_type;
/* "HoopLoop Stick A1B2": 19 bytes. Scan response = name AD (2 + 19) + manufacturer AD (2 + 5) = 28 of 31 bytes.
 * The full product name "HoopLoop Remote Stick" would need 35 and does not fit. */
static char s_name[24];

static int gap_event(struct ble_gap_event *ev, void *arg);

static int slot(uint16_t h) {
    for (int k = 0; k < MAX_CONN; k++) if (s_c[k].used && s_c[k].handle == h) return k;
    return -1;
}
static int count(void) { int n = 0; for (int k = 0; k < MAX_CONN; k++) n += s_c[k].used; return n; }
/* ATT payload per write or notification: MTU-3, never above the 512-byte attribute value limit (review I9). */
static uint16_t payload(const struct conn *c) {
    uint16_t p = (uint16_t)(c->mtu > 3 ? c->mtu - 3 : 20);
    return p > PC_ATT_MAX ? (uint16_t)PC_ATT_MAX : p;
}
#define UNAUTHED_FRAME_MAX 96                /* HELLO and IDENTIFY fit; an unbonded central cannot fill the queue (I5) */

/* A response frame goes out as notifications of at most MTU-3 bytes; the app joins them by the frame's len. */
static int send_frame(int link, uint32_t gen, const uint8_t *f, size_t n) {
    if (link < 0 || link >= MAX_CONN || !s_c[link].used || s_c[link].gen != gen) return -1;   /* an earlier phone's */
    struct conn *c = &s_c[link];
    size_t chunk = payload(c);
    for (size_t off = 0; off < n; off += chunk) {
        size_t k = n - off < chunk ? n - off : chunk;
        int rc = BLE_HS_ENOMEM;
        for (int tries = 0; tries < 50 && rc == BLE_HS_ENOMEM; tries++) {
            struct os_mbuf *om = ble_hs_mbuf_from_flat(f + off, (uint16_t)k);
            rc = om ? ble_gatts_notify_custom(c->handle, s_resp_handle, om) : BLE_HS_ENOMEM;   /* consumes om */
            if (rc == BLE_HS_ENOMEM) vTaskDelay(pdMS_TO_TICKS(10));
        }
        if (rc != 0) return -1;
    }
    return 0;
}

static void peer_of(uint16_t h, uint8_t out[7]);

/* The connection's security as NimBLE holds it NOW, and whether its identity address is a bond of ours (ble_auth.h).
 * The bond table is asked only for a link that is encrypted + authenticated + bonded. */
static ba_state_t state_of(struct conn *c) {
    ba_state_t s = { 0 };
    struct ble_gap_conn_desc d;
    if (ble_gap_conn_find(c->handle, &d) != 0) return s;
    s.conn = true;
    s.encrypted = d.sec_state.encrypted;
    s.authenticated = d.sec_state.authenticated;
    s.bonded = d.sec_state.bonded;
    if (ba_secure(&s)) {
        peer_of(c->handle, c->peer);
        s.bond_known = applink_bonded(c->peer);
    }
    return s;
}

/* Before a write of a link that is not authenticated is refused or dropped, look at the connection itself: a link
 * that is encrypted by a bond of ours IS the owner's, whatever the last security event said (or whether one came). */
static void look_again(int k) {
    struct conn *c = &s_c[k];
    if (c->authed) return;
    ba_state_t s = state_of(c);
    if (!ba_authed(&s)) return;
    c->authed = true;
    ESP_LOGI(TAG, "link %d: authenticated by its own state (no event had said so)", k);
    applink_auth(k, true, c->peer, payload(c));
}

static void on_frame(void *ctx, const uint8_t *f, size_t n) {
    int k = (int)(intptr_t)ctx;
    if (n == PF_HDR && (size_t)(f[6] | f[7] << 8) > PF_MAX_BODY) { (void)applink_cmd(k, f, PF_HDR, 100); return; }
    if (!s_c[k].authed && n > UNAUTHED_FRAME_MAX) return;     /* dropped unqueued */
    (void)applink_cmd(k, f, n, 100);
}

static int chr_access(uint16_t h, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg) {
    (void)attr;
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR && (uintptr_t)arg == 3) {
        /* "pair": readable only on an encrypted, authenticated link. Reading it is how the app starts pairing on
         * every platform (iOS has no pairing call: the Insufficient Authentication error makes it pair). */
        char id[STICK_ID_LEN + 1];
        stick_id_get(id, NULL);
        return os_mbuf_append(ctxt->om, id, STICK_ID_LEN) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_UNLIKELY;
    int k = slot(h);
    if (k < 0) return BLE_ATT_ERR_UNLIKELY;
    static uint8_t tmp[520];                 /* the NimBLE host task is the only caller */
    uint16_t len = 0;
    if (OS_MBUF_PKTLEN(ctxt->om) > sizeof tmp) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    if (ble_hs_mbuf_to_flat(ctxt->om, tmp, sizeof tmp, &len) != 0) return BLE_ATT_ERR_UNLIKELY;
    look_again(k);
    if ((uintptr_t)arg == 2) {               /* data: xfer id + offset + bytes; a full queue drops it (flow control) */
        if (s_c[k].authed) (void)applink_data(k, tmp, len);
        return 0;
    }
    /* command: a frame may arrive in several writes; joined by the header's len (pf_join: leftovers kept, resync) */
    pf_join_feed(&s_c[k].join, tmp, len, on_frame, (void *)(intptr_t)k);
    return 0;
}

static const struct ble_gatt_svc_def s_svcs[] = {
    { .type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &SVC.u,
      .characteristics = (struct ble_gatt_chr_def[]) {
          { .uuid = &CMD.u, .access_cb = chr_access, .arg = (void *)1, .flags = BLE_GATT_CHR_F_WRITE },
          { .uuid = &RESP.u, .access_cb = chr_access, .arg = (void *)0, .flags = BLE_GATT_CHR_F_NOTIFY,
            .val_handle = &s_resp_handle },
          { .uuid = &DATA.u, .access_cb = chr_access, .arg = (void *)2, .flags = BLE_GATT_CHR_F_WRITE_NO_RSP },
          { .uuid = &PAIR.u, .access_cb = chr_access, .arg = (void *)3,
            .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_READ_AUTHEN },
          { 0 } } },
    { 0 },
};

static void advertise(void) {
    if (count() >= MAX_CONN) return;
    ble_gap_adv_stop();
    struct ble_hs_adv_fields f;
    memset(&f, 0, sizeof f);
    f.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    f.uuids128 = (ble_uuid128_t *)&SVC;
    f.num_uuids128 = 1;
    f.uuids128_is_complete = 1;
    int rc = ble_gap_adv_set_fields(&f);
    struct ble_hs_adv_fields r;
    memset(&r, 0, sizeof r);
    r.name = (uint8_t *)s_name;
    r.name_len = (uint8_t)strlen(s_name);
    r.name_is_complete = 1;
    char id[STICK_ID_LEN + 1]; uint8_t colour;
    stick_id_get(id, &colour);
    /* company id (2) + protocol version + flags (bit0 pairing window open) + colour index */
    uint8_t mfg[5] = { MFG_ID & 0xFF, MFG_ID >> 8, PROTO_VERSION, applink_window_is_open() ? 1 : 0, colour };
    r.mfg_data = mfg;
    r.mfg_data_len = sizeof mfg;
    if (rc == 0) rc = ble_gap_adv_rsp_set_fields(&r);
    struct ble_gap_adv_params p;
    memset(&p, 0, sizeof p);
    p.conn_mode = BLE_GAP_CONN_MODE_UND;
    p.disc_mode = BLE_GAP_DISC_MODE_GEN;
    if (rc == 0) rc = ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER, &p, gap_event, NULL);
    if (rc != 0) { diag_note('V', rc); ESP_LOGW(TAG, "advertising failed: %d", rc); }
}

static void peer_of(uint16_t h, uint8_t out[7]) {
    struct ble_gap_conn_desc d;
    memset(out, 0, 7);
    if (ble_gap_conn_find(h, &d) != 0) return;
    out[0] = d.peer_id_addr.type;
    memcpy(out + 1, d.peer_id_addr.val, 6);
}

static int gap_event(struct ble_gap_event *ev, void *arg) {
    (void)arg;
    int k;
    switch (ev->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status != 0) { advertise(); return 0; }
        for (k = 0; k < MAX_CONN && s_c[k].used; k++) {}
        if (k == MAX_CONN) { ble_gap_terminate(ev->connect.conn_handle, BLE_ERR_CONN_LIMIT); return 0; }
        memset(&s_c[k], 0, sizeof s_c[k]);
        s_c[k].used = true;
        s_c[k].handle = ev->connect.conn_handle;
        s_c[k].mtu = 23;
        s_c[k].gen = applink_up(k, send_frame, payload(&s_c[k]), false, NULL);
        /* A bonded phone that reconnects gets encryption from us: iOS does not re-encrypt by itself (review I15). */
        {
            struct ble_gap_conn_desc d;
            struct ble_store_key_sec key;
            struct ble_store_value_sec val;
            if (ble_gap_conn_find(ev->connect.conn_handle, &d) == 0) {
                memset(&key, 0, sizeof key);
                key.peer_addr = d.peer_id_addr;
                ba_state_t st = { .conn = true, .encrypted = d.sec_state.encrypted };
                bool stored = ble_store_read_peer_sec(&key, &val) == 0;
                /* Not on a link that is encrypted already. NimBLE itself refuses a second procedure while one runs
                 * (the peer's own encryption start), and a request that then fails only ends in an event with a
                 * nonzero status, which no longer changes a link that is encrypted (ble_auth.h). */
                if (ba_request_security(stored, &st)) {
                    int rc = ble_gap_security_initiate(ev->connect.conn_handle);
                    if (rc != 0) ESP_LOGI(TAG, "link %d: security request not sent (%d)", k, rc);
                }
                ESP_LOGI(TAG, "link %d up: peer type %d, bond %s", k, d.peer_id_addr.type, stored ? "stored" : "none");
            }
        }
        advertise();                         /* the second connection may come in */
        return 0;
    case BLE_GAP_EVENT_DISCONNECT:
        k = slot(ev->disconnect.conn.conn_handle);
        if (k >= 0) {
            if (s_c[k].pairing) applink_passkey_result(false, NULL, NULL);   /* cancelled: nothing changes */
            s_c[k].used = false;
            applink_down(k);                 /* an open transfer is aborted and the disk goes back */
        }
        advertise();
        return 0;
    case BLE_GAP_EVENT_MTU:
        k = slot(ev->mtu.conn_handle);
        if (k >= 0) {
            s_c[k].mtu = ev->mtu.value;
            applink_auth(k, s_c[k].authed, s_c[k].peer, payload(&s_c[k]));
        }
        return 0;
    case BLE_GAP_EVENT_PASSKEY_ACTION: {
        k = slot(ev->passkey.conn_handle);
        uint32_t pk;
        if (k < 0 || ev->passkey.params.action != BLE_SM_IOACT_DISP || !applink_passkey_start(&pk)) {
            ESP_LOGI(TAG, "pairing refused (window closed or unsupported method)");
            ble_gap_terminate(ev->passkey.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            return 0;
        }
        s_c[k].pairing = true;
        struct ble_sm_io io = { .action = BLE_SM_IOACT_DISP, .passkey = pk };
        ble_sm_inject_io(ev->passkey.conn_handle, &io);
        return 0;
    }
    case BLE_GAP_EVENT_ENC_CHANGE: {
        k = slot(ev->enc_change.conn_handle);
        if (k < 0) return 0;
        struct conn *c = &s_c[k];
        struct ble_gap_conn_desc d;
        bool good = ev->enc_change.status == 0 && ble_gap_conn_find(c->handle, &d) == 0 &&
                    d.sec_state.encrypted && d.sec_state.authenticated && d.sec_state.bonded;
        bool was = c->authed;
        peer_of(c->handle, c->peer);
        if (c->pairing) {
            /* Wrong code, cancel or timeout: the window is OPEN again and the next attempt gets a new code. */
            applink_passkey_result(good, good ? c->peer : NULL, "BLE");
            c->pairing = false;
            /* The LCD's notice: paired, or the pairing failed after the code was shown (a wrong code, in practice).
             * A cancel ends in a disconnect instead and shows nothing. */
            lcd_ui_event(good ? LE_CONNECTED : LE_WRONG_CODE);
        }
        /* The link is the owner's by the connection's OWN state, not by this event's status (ble_auth.h): an event that
         * reports a failed attempt on a link that is still encrypted by a bond of ours changes nothing. */
        ba_state_t st = state_of(c);
        ba_verdict_t v = ba_on_enc_change(ev->enc_change.status, &st);
        c->authed = v.authed;
        ESP_LOGI(TAG, "link %d enc change: status %d, enc %d auth %d bonded %d, bond %s -> %s%s", k, ev->enc_change.status,
                 st.encrypted, st.authenticated, st.bonded, st.bond_known ? "known" : "unknown",
                 v.authed ? "authenticated" : "not authenticated", v.authed == was ? "" : " (changed)");
        if (v.drop) {
            /* Encrypted but not by an authenticated bond of ours (Just Works, or a bond we evicted): forget it. */
            ble_addr_t a = { .type = c->peer[0] };
            memcpy(a.val, c->peer + 1, 6);
            ble_gap_unpair(&a);
            ble_gap_terminate(c->handle, BLE_ERR_AUTH_FAIL);
            return 0;
        }
        applink_auth(k, c->authed, c->peer, payload(c));
        return 0;
    }
    case BLE_GAP_EVENT_REPEAT_PAIRING: {
        /* The phone forgot us but we still have its old bond: allowed only while the window is open. */
        if (!applink_window_is_open()) return BLE_GAP_REPEAT_PAIRING_IGNORE;
        struct ble_gap_conn_desc d;
        if (ble_gap_conn_find(ev->repeat_pairing.conn_handle, &d) == 0) ble_store_util_delete_peer(&d.peer_id_addr);
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    }
    case BLE_GAP_EVENT_ADV_COMPLETE:
        advertise();
        return 0;
    default:
        return 0;
    }
}

/* NimBLE's bond store is full (review I4, I14). A new bond is persisted only after the passkey check passed (ble_sm.c
 * persists keys only when the procedure succeeded, before the ENC_CHANGE event): then the least recently used bond
 * goes, by our table's order. Anything else (no passkey attempt running, a Just Works bond, a CCCD record) is
 * refused, so a stranger can never push a bond out. */
static int store_status(struct ble_store_status_event *ev, void *arg) {
    (void)arg;
    if (ev->event_code == BLE_STORE_EVENT_FULL) return 0;
    if (ev->event_code != BLE_STORE_EVENT_OVERFLOW) return BLE_HS_EUNKNOWN;
    int t = ev->overflow.obj_type;
    if (t != BLE_STORE_OBJ_TYPE_OUR_SEC && t != BLE_STORE_OBJ_TYPE_PEER_SEC) return BLE_HS_ESTORE_CAP;
    const ble_addr_t *who = &ev->overflow.value->sec.peer_addr;
    bool pairing = false;
    for (int k = 0; k < MAX_CONN; k++) {
        struct ble_gap_conn_desc d;
        if (s_c[k].used && s_c[k].pairing && ble_gap_conn_find(s_c[k].handle, &d) == 0 &&
            !ble_addr_cmp(&d.peer_id_addr, who))
            pairing = true;
    }
    uint8_t nc[7] = { who->type }, victim[7];
    memcpy(nc + 1, who->val, 6);
    if (!pairing || !applink_make_room(nc, victim)) return BLE_HS_ESTORE_CAP;
    ble_addr_t a = { .type = victim[0] };
    memcpy(a.val, victim + 1, 6);
    ble_store_util_delete_peer(&a);
    return 0;                                 /* NimBLE retries the write */
}

/* From the protocol task (I1): the slot rules ask to end a connection. ble_gap_terminate is safe from any task; the
 * DISCONNECT event then posts the link down as for any disconnect. */
void ble_link_close(int link, uint32_t gen) {
    if (link < 0 || link >= MAX_CONN || !s_c[link].used || s_c[link].gen != gen) return;
    ble_gap_terminate(s_c[link].handle, BLE_ERR_REM_USER_CONN_TERM);
}

/* The window opened or closed: the scan response's "pairing open" flag follows at once (review I13). */
void ble_link_adv_refresh(void) { if (ble_hs_synced()) advertise(); }

static void on_sync(void) {
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &s_own_addr_type);
    advertise();
}
static void on_reset(int reason) { ESP_LOGW(TAG, "host reset: %d", reason); }

static void host_task(void *arg) {
    (void)arg;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void ble_link_unpair(const uint8_t addr[7]) {
    ble_addr_t a = { .type = addr[0] };
    memcpy(a.val, addr + 1, 6);
    ble_gap_unpair(&a);
}
void ble_link_unpair_all(void) { ble_store_clear(); }

void ble_link_start(void) {
    if (nimble_port_init() != ESP_OK) { diag_note('B', 1); diag_heap("NimBLE init failed"); ESP_LOGE(TAG, "NimBLE init failed: the app link is off"); return; }
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.store_status_cb = store_status;
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_DISP_ONLY;   /* passkey shown on the LCD, typed on the phone */
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 1;
    ble_hs_cfg.sm_sc = 1;                             /* LE Secure Connections */
    ble_hs_cfg.sm_sc_only = 1;                        /* no legacy pairing */
    ble_hs_cfg.sm_sec_lvl = 4;                        /* SC + MITM: a request without MITM is refused (I14) */
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    char id[STICK_ID_LEN + 1];
    stick_id_get(id, NULL);
    snprintf(s_name, sizeof s_name, "HoopLoop Stick %s", id);
    ble_svc_gap_init();
    ble_svc_gatt_init();
    if (ble_gatts_count_cfg(s_svcs) != 0 || ble_gatts_add_svcs(s_svcs) != 0) {
        diag_note('B', 2);
        ESP_LOGE(TAG, "GATT table rejected");
        return;
    }
    ble_svc_gap_device_name_set(s_name);
    ble_store_config_init();
    nimble_port_freertos_init(host_task);
    diag_heap("NimBLE host");
    ESP_LOGI(TAG, "advertising as %s", s_name);
}
