#include "applink_core.h"
#include <string.h>

static const alc_env_t *E;
static pc_store_t *S;
static pw_t s_win;
static bond_table_t s_bonds;
static char s_name[PC_NAME_MAX + 1];
static uint32_t s_identify_until;
static uint8_t s_unpair_after[7];                         /* FORGET_ME: deleted after the response went out (M1) */
static bool s_unpair_pending;
static bool s_deauth_pending;                             /* FORGET_ALL: every link loses its bond after the answer */
/* Bonds removed one at a time (FORGET_ME, an LRU eviction): links that stood on one lose it on the applink task, after
 * the answer (review-3 minor: a Wi-Fi session stayed authenticated). Written under lk() from any task. */
static uint8_t s_drop[2][7];
static int s_ndrop;
static bool s_identify;
static bool s_ended;                                      /* alc_end_all: restarting, nothing more is handled */

static struct {
    bool up;
    uint32_t gen;
    al_send_fn send;
    pc_link_t l;
    uint8_t peer[7];
    uint32_t since, last;                                 /* up at, last frame at (BLE slot rules, I1) */
    bool closing;                                         /* asked the transport to close: once */
} s_links[AL_LINKS];

static void lk(void) { if (E->lock) E->lock(); }
static void ul(void) { if (E->unlock) E->unlock(); }
static uint32_t now(void) { return E->now_ms(); }
static void save(void) { if (E->save_bonds) E->save_bonds(&s_bonds); }
static bool is_ble(const uint8_t a[7]) { return a[0] != BT_USB_TYPE; }
static void drop_later(const uint8_t a[7]) {               /* lk() held */
    if (s_ndrop < 2) memcpy(s_drop[s_ndrop++], a, 7);
    else s_deauth_pending = true;                         /* cannot happen (one per command); fail closed */
}

/* ---- window and bonds ---- */
void alc_window_open(void) { lk(); pw_open(&s_win, now()); ul(); }
/* A short press, the end of a USB setup session, a factory reset: the window closes (D7), and with it the CDC setup
 * channel (refresh.c replugs). A passkey in progress is not cut off: its own result or its 60 s closes the window. */
void alc_window_close(void) { lk(); if (s_win.st == PW_OPEN) pw_close(&s_win, now()); ul(); }
static bool s_usb_keyed;                                 /* this USB session has stored the app key: its end closes the window */
bool alc_window_is_open(void) { lk(); bool o = pw_is_open(&s_win); ul(); return o; }

bool alc_passkey_start(uint32_t *passkey) {
    lk();
    bool ok = pw_passkey_start(&s_win, now(), E->random32());
    if (ok) *passkey = s_win.passkey;
    ul();
    return ok;
}

void alc_passkey_result(bool ok, const uint8_t peer[7], const char *platform) {
    bond_t ev;
    bool did = false;
    lk();
    if (ok && peer) {
        bt_add(&s_bonds, peer, platform, &ev, &did);      /* evicts the LRU only now, for a bond that exists */
        if (did) drop_later(ev.addr);
        save();
    }
    pw_passkey_result(&s_win, now(), ok && peer);
    ul();
    if (did && is_ble(ev.addr) && E->unpair) E->unpair(ev.addr);
}

bool alc_make_room(const uint8_t newcomer[7], uint8_t victim[7]) {
    lk();
    int i = -1;
    if (s_win.st == PW_PASSKEY && bt_find(&s_bonds, newcomer) < 0) i = bt_lru(&s_bonds, true);
    if (i >= 0) {
        memcpy(victim, s_bonds.b[i].addr, 7);
        bt_remove(&s_bonds, victim);
        drop_later(victim);                               /* its other sessions too (Wi-Fi), on the applink task */
        save();
    }
    ul();
    return i >= 0;
}

bool alc_bonded(const uint8_t peer[7]) {
    lk();
    int i = bt_find(&s_bonds, peer);
    /* The LRU order survives a restart (review M7), but the blob is rewritten only when the order changes: the same
     * phone reconnecting again and again is already the most recent (review-2 Minor: flash wear). */
    bool newest = i >= 0 && s_bonds.b[i].last_used == s_bonds.counter;
    bool b = bt_touch(&s_bonds, peer) >= 0;
    if (b && !newest) save();
    ul();
    return b;
}

int alc_bond_count(void) { lk(); int n = bt_count(&s_bonds); ul(); return n; }

bool alc_app_key_at(int i, uint8_t peer[7], uint8_t key[32]) {
    if (i < 0 || i >= PAIR_MAX_BONDS) return false;
    lk();
    bool ok = s_bonds.b[i].used && s_bonds.b[i].has_key;
    if (ok) { memcpy(peer, s_bonds.b[i].addr, 7); memcpy(key, s_bonds.b[i].app_key, 32); }
    ul();
    return ok;
}

void alc_forget_everything(void) { lk(); bt_clear(&s_bonds); pw_close(&s_win, now()); ul(); }
const bond_table_t *alc_bonds(void) { return &s_bonds; }

/* ---- device services the protocol reaches ---- */
static bool svc_window_open(void *c) { (void)c; return alc_window_is_open(); }
static void svc_identify(void *c) { (void)c; s_identify_until = now() + 3000u; s_identify = true; }
static proto_result_t svc_set_name(void *c, const char *name) {
    (void)c;
    if (E->save_name && !E->save_name(name)) return PR_INTERNAL;
    strncpy(s_name, name, PC_NAME_MAX);
    s_name[PC_NAME_MAX] = 0;
    return PR_OK;
}
static uint16_t svc_open_pairing(void *c) {
    (void)c;
    lk();
    pw_open(&s_win, now());
    uint16_t s = (uint16_t)pw_seconds_left(&s_win, now());
    ul();
    return s;
}
static proto_result_t svc_forget_me(void *c, void *peer) {
    (void)c;
    if (!peer) return PR_NOT_FOUND;
    lk();
    bool had = bt_remove(&s_bonds, peer);
    if (had) { save(); drop_later(peer); }
    ul();
    if (had && is_ble(peer)) { memcpy(s_unpair_after, peer, 7); s_unpair_pending = true; }
    return had ? PR_OK : PR_NOT_FOUND;
}
static proto_result_t svc_forget_all(void *c) {
    (void)c;
    lk();
    bt_clear(&s_bonds);
    save();
    pw_open(&s_win, now());
    ul();
    if (E->unpair_all) E->unpair_all();
    s_deauth_pending = true;
    return PR_OK;
}
/* peer NULL: the USB setup channel (inside the window only, pc_handle). There is no BLE bond to attach the key to, so
 * the key gets a bond of its own: type 0xFF + 6 random bytes, platform "USB" (design 5.7; review I16). */
static proto_result_t svc_app_key(void *c, void *peer, const uint8_t key[32]) {
    (void)c;
    uint8_t usb_addr[7];
    bond_t ev;
    bool did = false;
    lk();
    if (!peer) {
        for (int j = 0; j < PAIR_MAX_BONDS; j++)         /* the USB bond this key replaces in place: its sessions end */
            if (s_bonds.b[j].used && s_bonds.b[j].addr[0] == BT_USB_TYPE) drop_later(s_bonds.b[j].addr);
        usb_addr[0] = BT_USB_TYPE;
        E->fill_random(usb_addr + 1, 6);
        bt_add(&s_bonds, usb_addr, "USB", &ev, &did);
        peer = usb_addr;
        s_usb_keyed = true;
    }
    int i = bt_find(&s_bonds, peer);
    if (i >= 0) { memcpy(s_bonds.b[i].app_key, key, 32); s_bonds.b[i].has_key = true; }
    if (did) drop_later(ev.addr);
    if (i >= 0 || did) save();
    ul();
    if (did && is_ble(ev.addr) && E->unpair) E->unpair(ev.addr);   /* the LRU bond that made room */
    return i >= 0 ? PR_OK : PR_NOT_PAIRED;
}
static uint8_t svc_bond_count(void *c) { (void)c; return (uint8_t)alc_bond_count(); }

void alc_init(const alc_env_t *env, pc_store_t *store, const bond_table_t *bonds, const char *name) {
    E = env;
    S = store;
    pw_init(&s_win);
    if (bonds) s_bonds = *bonds; else bt_init(&s_bonds);
    s_name[0] = 0;
    if (name) { strncpy(s_name, name, PC_NAME_MAX); s_name[PC_NAME_MAX] = 0; }
    memset(s_links, 0, sizeof s_links);
    s_identify = false;
    s_ended = false;
    s_usb_keyed = false;
    pc_reset();
    store->name = s_name;
    store->window_open = svc_window_open;
    store->identify = svc_identify;
    store->set_name = svc_set_name;
    store->open_pairing = svc_open_pairing;
    store->forget_me = svc_forget_me;
    store->forget_all = svc_forget_all;
    store->app_key_set = svc_app_key;
    store->bond_count = svc_bond_count;
    if (bt_count(&s_bonds) == 0) pw_open(&s_win, now());  /* a new stick starts paired-to-nobody and open (D7) */
}

/* ---- links ---- */
static bool live_gen(int k, uint32_t gen) { return !s_ended && k >= 0 && k < AL_LINKS && s_links[k].up && s_links[k].gen == gen; }
static pc_link_kind_t kind_of(int k) {
    return k == AL_LINK_USB ? PC_LINK_USB : k == AL_LINK_WIFI ? PC_LINK_WIFI : PC_LINK_BLE;
}

static bool is_ble_link(int k) { return k == AL_LINK_BLE0 || k == AL_LINK_BLE1; }
/* The LCD's done / failed notice: a send (one transfer id) ends when the link's upload goes away or a new one takes
 * its place; it is committed only when SEND_COMMIT answered OK. */
static uint8_t open_xfer(int k) { return s_links[k].l.u ? s_links[k].l.x.id : 0; }
static void ended(int k, uint8_t was, bool committed) {
    if (was && open_xfer(k) != was && E->send_ended) E->send_ended(committed);
}
static void close_link(int k) {
    if (s_links[k].closing) return;
    s_links[k].closing = true;
    if (E->close_link) E->close_link(k, s_links[k].gen);
}
static bool passkey_running(void) { lk(); bool r = s_win.st == PW_PASSKEY; ul(); return r; }

void alc_up(int k, uint32_t gen, al_send_fn send, uint16_t mtu_payload, bool authed, const uint8_t peer[7]) {
    if (s_ended || k < 0 || k >= AL_LINKS) return;
    if (s_links[k].up) { uint8_t w = open_xfer(k); pc_link_end(S, &s_links[k].l); ended(k, w, false); }   /* a missed DOWN */
    s_links[k].up = true;
    s_links[k].gen = gen;
    s_links[k].send = send;
    pc_link_init(&s_links[k].l, authed, mtu_payload);
    s_links[k].l.kind = kind_of(k);
    memset(s_links[k].peer, 0, 7);
    if (peer) memcpy(s_links[k].peer, peer, 7);
    /* The bonded peer: a Wi-Fi session's key owner, a BLE bond once encrypted; never on the USB channel (I16). */
    s_links[k].l.peer = peer && k != AL_LINK_USB ? s_links[k].peer : NULL;
    s_links[k].since = s_links[k].last = now();
    s_links[k].closing = false;
    /* At most one unauthenticated BLE link (I1): the other slot stays free for the owner. The older stranger goes,
     * unless it is within the grace a bonded phone needs to encrypt, or a passkey attempt runs: then the newcomer. */
    int o = k == AL_LINK_BLE0 ? AL_LINK_BLE1 : AL_LINK_BLE0;
    if (is_ble_link(k) && !authed && s_links[o].up && !s_links[o].l.authed && !s_links[o].closing) {
        if (!passkey_running() && now() - s_links[o].since >= ALC_UNAUTH_GRACE_MS) close_link(o);
        else close_link(k);
    }
}

static void usb_session_ended(void) {
    if (!s_usb_keyed) return;                            /* setup that stored no key is not "finished": the window stays */
    s_usb_keyed = false;
    alc_window_close();
}

void alc_down(int k, uint32_t gen) {
    if (!live_gen(k, gen)) return;
    uint8_t w = open_xfer(k);
    pc_link_end(S, &s_links[k].l);                       /* an open transfer is aborted: temp deleted, disk given back */
    ended(k, w, false);
    s_links[k].up = false;
    if (k == AL_LINK_USB) usb_session_ended();
}

void alc_auth(int k, uint32_t gen, bool authed, const uint8_t peer[7], uint16_t mtu_payload) {
    if (!live_gen(k, gen)) return;
    s_links[k].l.authed = authed;
    if (peer) { memcpy(s_links[k].peer, peer, 7); s_links[k].l.peer = k != AL_LINK_USB ? s_links[k].peer : NULL; }
    if (mtu_payload) s_links[k].l.mtu_payload = mtu_payload;
}

/* Links standing on a bond that is gone stop being authenticated (their send ends); BLE ones are closed. FORGET_ALL:
 * every link. Applink task only, after the command's answer went out. */
static void drop_bonds(void) {
    uint8_t d[2][7];
    lk();
    bool all = s_deauth_pending;
    int nd = s_ndrop;
    memcpy(d, s_drop, sizeof d);
    s_deauth_pending = false;
    s_ndrop = 0;
    ul();
    if (!all && !nd) return;
    for (int j = 0; j < AL_LINKS; j++) {
        if (!s_links[j].up || j == AL_LINK_USB || !s_links[j].l.authed) continue;
        bool hit = all;
        for (int i = 0; i < nd && !hit; i++) hit = !memcmp(s_links[j].peer, d[i], 7);
        if (!hit) continue;
        uint8_t wj = open_xfer(j);
        pc_link_end(S, &s_links[j].l);
        ended(j, wj, false);
        s_links[j].l.authed = false;
        s_links[j].l.peer = NULL;
        if (all && is_ble_link(j)) close_link(j);         /* one bond: NimBLE's unpair ends its BLE connection */
    }
}

void alc_cmd(int k, uint32_t gen, const uint8_t *frame, size_t n) {
    static uint8_t out[PF_HDR + PF_MAX_BODY];
    if (!live_gen(k, gen)) return;                       /* queued by a connection that has ended (I5) */
    s_links[k].last = now();
    uint8_t w = open_xfer(k);
    size_t r = pc_handle(S, &s_links[k].l, frame, n, now(), out, sizeof out);
    ended(k, w, r >= PF_HDR && n >= 2 && frame[1] == PC_SEND_COMMIT && out[4] == PR_OK);
    if (r && s_links[k].send) s_links[k].send(k, s_links[k].gen, out, r);
    if (s_unpair_pending) {                              /* NimBLE's unpair ends the connection: answer first */
        s_unpair_pending = false;
        if (E->unpair) E->unpair(s_unpair_after);
    }
    drop_bonds();
}

static void notify_ack(int k) {
    uint8_t f[PF_HDR + 6];
    f[PF_HDR] = PC_NOTIFY_SEND_ACK;
    f[PF_HDR + 1] = s_links[k].l.x.id;
    uint32_t have = s_links[k].l.x.have;
    for (int i = 0; i < 4; i++) f[PF_HDR + 2 + i] = (uint8_t)(have >> (8 * i));
    pf_encode_hdr(f, sizeof f, PF_OP_NOTIFY, 0, 0, 0, 6);
    if (s_links[k].send) s_links[k].send(k, s_links[k].gen, f, sizeof f);
}

void alc_data(int k, uint32_t gen, const uint8_t *data, size_t n) {
    if (!live_gen(k, gen)) return;
    s_links[k].last = now();
    uint8_t w = open_xfer(k);
    if (pc_data(S, &s_links[k].l, data, n, now())) notify_ack(k);
    ended(k, w, false);
}

void alc_tick(void) {
    uint32_t t = now();
    if (s_ended) return;
    drop_bonds();                                        /* a bond evicted by a pairing on the BLE task */
    for (int k = 0; k < AL_LINKS; k++) {
        if (!s_links[k].up) continue;
        uint8_t w = open_xfer(k);
        (void)pc_tick(S, &s_links[k].l, t);
        ended(k, w, false);
    }
    bool pk = passkey_running();
    for (int k = 0; k < AL_LINKS; k++) {
        if (!s_links[k].up || !is_ble_link(k) || pk) continue;
        if (!s_links[k].l.authed ? t - s_links[k].since >= ALC_UNAUTH_MS : t - s_links[k].last >= ALC_IDLE_MS)
            close_link(k);
    }
    lk();
    pw_tick(&s_win, t);
    ul();
    if (s_identify && (int32_t)(t - s_identify_until) >= 0) s_identify = false;
}

void alc_lost(int k) {
    if (k < 0 || k >= AL_LINKS || !s_links[k].up) return;
    uint32_t g = s_links[k].gen;
    uint8_t w = open_xfer(k);
    pc_link_end(S, &s_links[k].l);
    ended(k, w, false);
    s_links[k].up = false;
    if (k == AL_LINK_USB) usb_session_ended();
    if (E->close_link) E->close_link(k, g);
}

void alc_end_all(void) {
    for (int k = 0; k < AL_LINKS; k++) {
        if (!s_links[k].up) continue;
        uint8_t w = open_xfer(k);
        pc_link_end(S, &s_links[k].l);
        ended(k, w, false);
        s_links[k].up = false;
    }
    s_ended = true;
}

const pc_link_t *alc_link(int k) { return k >= 0 && k < AL_LINKS && s_links[k].up ? &s_links[k].l : NULL; }

void alc_view(alc_view_t *v) {
    memset(v, 0, sizeof *v);
    lk();
    v->win = s_win;
    ul();
    v->identify = s_identify;
    v->bonds = (uint8_t)alc_bond_count();
    for (int k = 0; k < AL_LINKS; k++) {
        if (s_links[k].up && s_links[k].l.authed) v->apps++;
        if (!v->receiving && s_links[k].up && s_links[k].l.x.state == XS_RECEIVING) {
            const pc_link_t *l = &s_links[k].l;
            v->receiving = true;
            v->percent = xfer_percent(&l->x);
            v->rx_have = l->x.have;
            v->rx_size = l->x.size;
            /* the last path part; one too long for the view keeps only its extension (the LCD shows that) */
            const char *base = strrchr(l->path, '/');
            base = base ? base + 1 : l->path;
            if (strlen(base) >= sizeof v->rx_path) { const char *dot = strrchr(base, '.'); base = dot ? dot : ""; }
            size_t n = strlen(base) < sizeof v->rx_path ? strlen(base) : 0;   /* no fitting extension: empty */
            memcpy(v->rx_path, base, n); v->rx_path[n] = 0;
        }
    }
}
