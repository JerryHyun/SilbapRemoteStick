/* applink_core end to end on the host: link events in (as the BLE, Wi-Fi and USB glue post them, with their
 * generations), frames out through a fake transport, over the real proto_cmd + store_fs + fsops on a folder and the
 * real disk gate (fake_disk.c). The review found the command layer's own glue (applink.c) never exercised: this is
 * that glue without FreeRTOS. Pairing is driven the way ble_link.c drives it: passkey start, NimBLE's store overflow
 * (alc_make_room) only after a passed passkey, the result. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "t.h"
#include "applink_core.h"
#include "fake_disk.h"
#include "xfer.h"
#include "refresh_policy.h"

/* ---- environment ---- */
static uint32_t rng = 12345;
static int saves, unpairs, unpair_alls;
static uint8_t unpaired[8][7];
static int order;                       /* event order: response sent vs unpair (M1) */
static int sent_at, unpaired_at;
static uint32_t env_now(void) { return fd_now; }
static uint32_t env_rand(void) { rng = rng * 1103515245u + 12345u; return rng >> 4; }
static void env_fill(uint8_t *p, size_t n) { for (size_t i = 0; i < n; i++) p[i] = (uint8_t)env_rand(); }
static void env_save(const bond_table_t *t) { (void)t; saves++; }
static void env_unpair(const uint8_t a[7]) { if (unpairs < 8) memcpy(unpaired[unpairs], a, 7); unpairs++; unpaired_at = ++order; }
static void env_unpair_all(void) { unpair_alls++; }
static int closes[4]; static uint32_t closed_gen[4];
static void env_close(int k, uint32_t g) { if (k >= 0 && k < 4) { closes[k]++; closed_gen[k] = g; } }
static int sends_ok, sends_failed;
static void env_send_ended(bool ok) { if (ok) sends_ok++; else sends_failed++; }
static const alc_env_t ENV = { .now_ms = env_now, .random32 = env_rand, .fill_random = env_fill, .save_bonds = env_save,
                               .unpair = env_unpair, .unpair_all = env_unpair_all, .close_link = env_close,
                               .send_ended = env_send_ended };

/* ---- fake transport: every frame a link sends is kept; the test reads the last response and counts acks ---- */
static pc_store_t S;
static struct { uint8_t f[PF_HDR + PF_MAX_BODY]; size_t n; int acks; uint32_t ack_have; int frames; } T[AL_LINKS];
static uint32_t tgen[AL_LINKS];        /* the transport's own idea of the connection on each slot */
static int tx(int k, uint32_t g, const uint8_t *f, size_t n) {
    if (g != tgen[k]) return -1;        /* as ble_link/wifi_link: a frame for an earlier connection is dropped (I5) */
    if (n >= PF_HDR + 2 && f[1] == PF_OP_NOTIFY && f[PF_HDR] == PC_NOTIFY_SEND_ACK) {
        T[k].acks++;
        T[k].ack_have = (uint32_t)f[PF_HDR + 2] | (uint32_t)f[PF_HDR + 3] << 8 | (uint32_t)f[PF_HDR + 4] << 16 |
                        (uint32_t)f[PF_HDR + 5] << 24;
        return 0;
    }
    memcpy(T[k].f, f, n); T[k].n = n; T[k].frames++; sent_at = ++order;
    return 0;
}

static uint32_t gen[AL_LINKS];
static uint16_t seq;
static uint8_t body[PF_MAX_BODY];
static pf_wr_t W;
static pf_rd_t RD;
static void start(void) { pf_wr_init(&W, body, sizeof body); }
/* Sends one command on link k with generation g; returns the status, or -1 when nothing came back. */
static int cmd_gen(int k, uint32_t g, uint8_t op) {
    uint8_t req[PF_HDR + PF_MAX_BODY];
    size_t n = pf_encode_hdr(req, sizeof req, op, ++seq, 0, 0, (uint16_t)W.at);
    memcpy(req + PF_HDR, body, W.at);
    int before = T[k].frames;
    alc_cmd(k, g, req, n);
    if (T[k].frames == before) return -1;
    pf_frame_t r;
    if (pf_decode(T[k].f, T[k].n, &r, NULL) != PR_OK || r.seq != seq) return -2;
    pf_rd_init(&RD, r.body, r.len);
    return r.status;
}
static int cmd(int k, uint8_t op) { return cmd_gen(k, gen[k], op); }
static void up(int k, bool authed, const uint8_t *peer, uint16_t mtu) {
    tgen[k] = ++gen[k];
    alc_up(k, gen[k], tx, mtu, authed, peer);
}

static void boot(int bonds_pre) {
    fd_boot(&S, NULL);
    S.fw_version = "test"; S.stick_id = "K7QX";
    saves = unpairs = unpair_alls = 0;
    memset(T, 0, sizeof T); memset(closes, 0, sizeof closes); sends_ok = sends_failed = 0;
    alc_init(&ENV, &S, NULL, "");
    for (int i = 0; i < bonds_pre; i++) {                      /* devices paired earlier, oldest first */
        uint8_t a[7] = { 1, 0, 0, 0, 0, 0, (uint8_t)(10 + i) }, v[7];
        uint32_t pk;
        alc_window_open();
        T_CHECK(alc_passkey_start(&pk));
        if (alc_bond_count() == PAIR_MAX_BONDS) T_CHECK(alc_make_room(a, v));
        alc_passkey_result(true, a, "BLE");
        fd_now += 1000;
    }
    saves = unpairs = 0;
}
static void addr(uint8_t a[7], int i) { memset(a, 0, 7); a[0] = 1; a[6] = (uint8_t)(10 + i); }

/* BLE pairing as ble_link.c drives it, then the link is authenticated. */
static void ble_pair(int k, const uint8_t a[7]) {
    uint32_t pk;
    T_CHECK(alc_passkey_start(&pk));
    alc_passkey_result(true, a, "BLE");
    alc_auth(k, gen[k], alc_bonded(a), a, 0);
}

static uint8_t design[30000];
static int begin(int k, const char *path, uint32_t size, uint32_t crc, uint8_t onc, uint8_t *id, uint16_t *chunk) {
    start(); pf_put_str(&W, path); pf_put_u32(&W, size); pf_put_u32(&W, crc); pf_put_u8(&W, onc);
    int rc = cmd(k, PC_SEND_BEGIN);
    if (rc == PR_OK) { pf_get_u8(&RD, id); pf_get_u16(&RD, chunk); }
    return rc;
}
static void data(int k, uint8_t id, uint32_t off, const uint8_t *p, uint32_t n) {
    uint8_t w[600];
    w[0] = id; for (int i = 0; i < 4; i++) w[1 + i] = (uint8_t)(off >> (8 * i));
    memcpy(w + 5, p, n);
    alc_data(k, gen[k], w, n + 5);
}
static int commit(int k, uint8_t id, char *name) {
    start(); pf_put_u8(&W, id);
    int rc = cmd(k, PC_SEND_COMMIT);
    if (rc == PR_OK) { char folder[80]; pf_get_str(&RD, folder, sizeof folder); pf_get_str(&RD, name, 260); }
    return rc;
}

/* ---- sessions ---- */

/* Pairing success: a new stick is open; HELLO works unbonded, INFO does not; the passkey pairing bonds the device,
 * closes the window, and the link then runs bonded commands. */
static void s_pairing_success(void) {
    boot(0);
    T_CHECK(alc_window_is_open());
    uint8_t a[7]; addr(a, 1);
    up(0, false, NULL, 182);
    start(); pf_put_u8(&W, PROTO_VERSION); pf_put_u8(&W, PROTO_VERSION); pf_put_u32(&W, 0); pf_put_str(&W, "iPad");
    T_EQ_INT(cmd(0, PC_HELLO), PR_OK);
    start(); T_EQ_INT(cmd(0, PC_INFO), PR_NOT_PAIRED);
    ble_pair(0, a);
    T_EQ_INT(alc_bond_count(), 1); T_CHECK(!alc_window_is_open()); T_CHECK(saves >= 1);
    start(); T_EQ_INT(cmd(0, PC_INFO), PR_OK);
}

/* Pairing failure: wrong codes, cancels and timeouts change nothing persistent, never lock, and every attempt shows a
 * new code. With 8 bonds stored, a stranger repeating start-and-cancel cannot evict anyone (review I4). */
static void s_pairing_failure_untouched(void) {
    boot(PAIR_MAX_BONDS);
    bond_table_t before = *alc_bonds();
    alc_window_open();
    uint32_t last = 1000000, pk;
    for (int i = 0; i < 50; i++) {
        T_CHECK(alc_passkey_start(&pk));
        T_CHECK(pk != last); T_CHECK(pk < 1000000u);
        last = pk;
        if (i % 3 == 2) { fd_now += PAIR_PASSKEY_MS; alc_tick(); }   /* timeout: back to OPEN */
        else alc_passkey_result(false, NULL, NULL);                  /* wrong code or cancel */
        T_CHECK(alc_window_is_open());
    }
    T_CHECK(!memcmp(&before, alc_bonds(), sizeof before)); T_EQ_INT(saves, 0); T_EQ_INT(unpairs, 0);
    uint8_t x[7] = { 1, 9, 9, 9, 9, 9, 9 }, v[7];
    T_CHECK(!alc_make_room(x, v));                               /* no passkey attempt running: refused */
    T_CHECK(!memcmp(&before, alc_bonds(), sizeof before));
    T_CHECK(alc_passkey_start(&pk));                             /* a Just Works peer never reaches this */
    uint8_t known[7]; addr(known, 3);
    T_CHECK(!alc_make_room(known, v));                           /* a known peer frees nothing */
    alc_passkey_result(false, NULL, NULL);
    T_CHECK(!memcmp(&before, alc_bonds(), sizeof before));
    fd_now += PAIR_WINDOW_MS; alc_tick();
    T_CHECK(!alc_window_is_open());                              /* the 5 minutes still end */
}

/* The ninth bond evicts the least recently used one, only after its own pairing succeeded: through NimBLE's store
 * overflow (alc_make_room) and through the table alone; a device that reconnected recently is kept. */
static void s_ninth_bond(void) {
    boot(PAIR_MAX_BONDS);
    uint8_t a0[7], a1[7], a2[7], nine[7] = { 1, 7, 7, 7, 7, 7, 7 }, v[7];
    addr(a0, 0); addr(a1, 1); addr(a2, 2);
    T_CHECK(alc_bonded(a0));                                     /* device 0 reconnects: most recent now */
    alc_window_open();
    uint32_t pk;
    T_CHECK(alc_passkey_start(&pk));
    T_CHECK(alc_make_room(nine, v));                             /* keys persisted after the passkey passed */
    T_CHECK(!memcmp(v, a1, 7));
    alc_passkey_result(true, nine, "BLE");
    T_EQ_INT(alc_bond_count(), 8);
    T_CHECK(bt_find(alc_bonds(), nine) >= 0); T_CHECK(bt_find(alc_bonds(), a1) < 0); T_CHECK(bt_find(alc_bonds(), a0) >= 0);
    T_EQ_INT(unpairs, 0);                                        /* ble_link deletes the victim itself */
    uint8_t ten[7] = { 1, 8, 8, 8, 8, 8, 8 };                    /* no overflow event: the table makes room */
    alc_window_open();
    T_CHECK(alc_passkey_start(&pk));
    alc_passkey_result(true, ten, "BLE");
    T_EQ_INT(alc_bond_count(), 8); T_EQ_INT(unpairs, 1); T_CHECK(!memcmp(unpaired[0], a2, 7));
}

/* Review I5: DOWN and UP of a slot lost or late; a command still queued from the old, authenticated connection is
 * dropped, and the new central on the slot is not authenticated. */
static void s_stale_generation(void) {
    boot(1);
    uint8_t a[7]; addr(a, 0);
    up(0, false, NULL, 182);
    alc_auth(0, gen[0], alc_bonded(a), a, 0);
    uint32_t old = gen[0];
    start(); T_EQ_INT(cmd(0, PC_INFO), PR_OK);
    up(0, false, NULL, 182);                                     /* a stranger on the same slot, DOWN never seen */
    start(); T_EQ_INT(cmd_gen(0, old, PC_INFO), -1);             /* the old connection's queued command: dropped */
    alc_auth(0, old, true, a, 0);                                /* a late AUTH of the old connection: dropped */
    start(); T_EQ_INT(cmd(0, PC_INFO), PR_NOT_PAIRED);
    alc_down(0, old);                                            /* a late DOWN does not end the new link */
    T_CHECK(alc_link(0) != NULL);
}

/* Review I16: the USB setup channel inside the window: APP_KEY_SET makes a bond "USB" of its own, and the key is
 * found by the Wi-Fi handshake's walk; outside the window the channel answers PAIRING_CLOSED. FORGET_ME has no peer. */
static void s_usb_app_key(void) {
    boot(1);
    alc_window_open();
    up(AL_LINK_USB, true, NULL, 0);
    start(); for (int i = 0; i < 32; i++) pf_put_u8(&W, (uint8_t)i);
    T_EQ_INT(cmd(AL_LINK_USB, PC_APP_KEY_SET), PR_OK);
    T_EQ_INT(alc_bond_count(), 2);
    int found = 0; uint8_t p[7], key[32];
    for (int i = 0; i < PAIR_MAX_BONDS; i++) if (alc_app_key_at(i, p, key) && p[0] == BT_USB_TYPE && key[31] == 31) found++;
    T_EQ_INT(found, 1);
    start(); T_EQ_INT(cmd(AL_LINK_USB, PC_FORGET_ME), PR_WRONG_LINK);
    fd_now += PAIR_WINDOW_MS; alc_tick();
    start(); T_EQ_INT(cmd(AL_LINK_USB, PC_INFO), PR_PAIRING_CLOSED);
}

/* review-2 I4: the USB key's bond is one bond, replaced by a new USB key-set, and never the one a BLE newcomer
 * evicts. */
static int usb_bonds(void) {
    int n = 0; uint8_t p[7], key[32];
    for (int i = 0; i < PAIR_MAX_BONDS; i++) if (alc_app_key_at(i, p, key) && p[0] == BT_USB_TYPE) n++;
    return n;
}
static void s_usb_bond_kept(void) {
    boot(1);
    alc_window_open();
    up(AL_LINK_USB, true, NULL, 0);
    for (int k = 0; k < 3; k++) {                                 /* three key-sets: still one USB bond */
        start(); for (int i = 0; i < 32; i++) pf_put_u8(&W, (uint8_t)(i + k));
        T_EQ_INT(cmd(AL_LINK_USB, PC_APP_KEY_SET), PR_OK);
    }
    T_EQ_INT(usb_bonds(), 1);
    T_EQ_INT(alc_bond_count(), 2);
    for (int i = 1; i < PAIR_MAX_BONDS + 2; i++) {               /* BLE devices until the table is long full */
        uint8_t a[7], v[7]; addr(a, i);
        uint32_t pk;
        alc_window_open();
        T_CHECK(alc_passkey_start(&pk));
        if (alc_bond_count() == PAIR_MAX_BONDS) T_CHECK(alc_make_room(a, v));
        alc_passkey_result(true, a, "BLE");
    }
    T_EQ_INT(alc_bond_count(), PAIR_MAX_BONDS);
    T_EQ_INT(usb_bonds(), 1);                                      /* the USB key survived every BLE newcomer */
}

/* review-2 I5: phone A disconnects while its command is still queued; phone B takes the same BLE slot before the
 * protocol task sees A's DOWN. A's answer (A's file names) must not reach B: the transport drops it by generation. */
static void s_response_not_crossed(void) {
    boot(1);
    uint8_t a[7]; addr(a, 0);
    up(0, false, NULL, 244); alc_auth(0, gen[0], alc_bonded(a), a, 0);
    uint32_t ga = gen[0];
    tgen[0] = ga + 1;                                    /* B connected in the transport; its UP is still queued */
    int before = T[0].frames;
    start(); pf_put_str(&W, ""); pf_put_u8(&W, 0); pf_put_u16(&W, 0);
    T_EQ_INT(cmd_gen(0, ga, PC_INFO), -1);               /* A's command runs, its answer goes nowhere */
    T_EQ_INT(T[0].frames, before);
    gen[0] = ga + 1;
    alc_up(0, gen[0], tx, 244, false, NULL);             /* B's UP */
    start(); T_EQ_INT(cmd(0, PC_HELLO) >= 0, 1);         /* B is answered on its own connection */
}

/* review-2 I1: a stranger in radio range must not hold the BLE slots. An unauthenticated link is closed after
 * ALC_UNAUTH_MS (not while a passkey attempt runs), an authenticated one after ALC_IDLE_MS without a frame, and a
 * second unauthenticated link closes the older one (past a short grace for a bonded phone's encryption), so one slot
 * is always free for the owner. The Wi-Fi and USB links keep their own rules. */
static void s_ble_slots_not_held(void) {
    boot(1);
    uint8_t a[7]; addr(a, 0);
    up(0, false, NULL, 244);                                     /* a stranger */
    fd_now += ALC_UNAUTH_MS - 1000; alc_tick(); T_EQ_INT(closes[0], 0);
    start(); cmd(0, PC_HELLO);                                   /* frames do not keep a stranger in */
    fd_now += 1000; alc_tick(); T_EQ_INT(closes[0], 1); T_EQ_INT(closed_gen[0], gen[0]);
    alc_tick(); T_EQ_INT(closes[0], 1);                          /* asked once */
    alc_down(0, gen[0]);
    up(0, false, NULL, 244);                                     /* stranger again, then a second stranger */
    fd_now += ALC_UNAUTH_GRACE_MS;
    up(1, false, NULL, 244);
    T_EQ_INT(closes[0], 1 + 1); T_EQ_INT(closes[1], 0);           /* the older one goes: slot 0 is free again */
    alc_down(0, gen[0]);
    up(0, false, NULL, 244);                                     /* a third stranger within the grace: it goes */
    T_EQ_INT(closes[0], 3); T_EQ_INT(closes[1], 0);
    alc_down(0, gen[0]);
    fd_now += ALC_UNAUTH_GRACE_MS;
    up(0, false, NULL, 244);                                     /* the owner's phone */
    T_EQ_INT(closes[1], 1); T_EQ_INT(closes[0], 3);               /* slot 1 is older than the grace: it goes */
    alc_auth(0, gen[0], alc_bonded(a), a, 0);                    /* bonded: encrypted and in */
    alc_down(1, gen[1]);
    up(1, false, NULL, 244);                                     /* a stranger cannot push the owner out */
    T_EQ_INT(closes[0], 3); T_EQ_INT(closes[1], 1);               /* (it has its own 60 s) */
    fd_now += ALC_IDLE_MS - 1; alc_tick(); T_EQ_INT(closes[0], 3);
    start(); T_EQ_INT(cmd(0, PC_HELLO) >= 0, 1);                 /* the owner's frames keep the owner in */
    fd_now += ALC_IDLE_MS - 1; alc_tick(); T_EQ_INT(closes[0], 3);
    fd_now += 1; alc_tick(); T_EQ_INT(closes[0], 4);             /* 60 s silent: closed as protocol.md says */
    /* a passkey attempt in progress is not cut */
    boot(0); up(0, false, NULL, 244);
    fd_now += 30000;
    uint32_t pk; T_CHECK(alc_passkey_start(&pk));                 /* the person types the code for 31 s */
    fd_now += ALC_UNAUTH_MS - 30000 + 1000; alc_tick(); T_EQ_INT(closes[0], 0);
    up(1, false, NULL, 244); T_EQ_INT(closes[0], 0);               /* nor pushed out by a newcomer */
}

/* review-2 I3: a restart (the 15 s factory reset, a settings restart) while a send is open. Before the stick restarts
 * the protocol task ends every link: the open send is aborted the normal way (temp removed, disk back), and nothing
 * more is handled, so the restart is never a power cut in the middle of a commit. */
static void s_restart_ends_sends(void) {
    boot(1);
    uint8_t a[7]; addr(a, 0);
    up(0, false, NULL, 244); alc_auth(0, gen[0], alc_bonded(a), a, 0);
    uint8_t id; uint16_t chunk;
    T_EQ_INT(begin(0, "EMB/Embf/R.JEF", 20000, 0, 0, &id, &chunk), PR_OK);
    data(0, id, 0, design, chunk);
    T_CHECK(!fd_attached); T_EQ_INT(fd_count_tmp(), 1);             /* the temp (no record) */
    alc_end_all();
    T_CHECK(fd_attached); T_EQ_INT(fd_count_tmp(), 0); T_CHECK(!fd_exists("EMB/Embf/R.JEF"));
    start(); T_EQ_INT(cmd(0, PC_HELLO), -1);                     /* nothing more is handled */
    T_EQ_INT(begin(0, "EMB/Embf/R.JEF", 20000, 0, 0, &id, &chunk), -1);
    T_EQ_INT(fd_count_tmp(), 0);
}

/* review-2 I6: the transport tasks never wait for a full control queue (the TinyUSB task would stop serving the
 * machine's reads). An event that could not be queued marks the link lost; the protocol task then ends whatever runs
 * on it, whatever its generation, and the transport is asked to drop the connection (the phone reconnects). */
static void s_lost_event_ends_link(void) {
    boot(1);
    uint8_t a[7]; addr(a, 0);
    up(0, false, NULL, 244); alc_auth(0, gen[0], alc_bonded(a), a, 0);
    uint8_t id; uint16_t chunk;
    T_EQ_INT(begin(0, "EMB/Embf/L.JEF", 20000, 0, 0, &id, &chunk), PR_OK);
    T_CHECK(!fd_attached);
    alc_lost(0);
    T_CHECK(fd_attached); T_EQ_INT(fd_count_tmp(), 0); T_EQ_INT(closes[0], 1);
    start(); T_EQ_INT(cmd(0, PC_HELLO), -1);                     /* the old generation is gone */
    up(0, false, NULL, 244); start(); T_EQ_INT(cmd(0, PC_HELLO) >= 0, 1);   /* the reconnect works */
}

/* review-2 Minor: FORGET_ALL drops every bond; links that were authenticated by one of them stop being authenticated
 * right after the answer (they used to stay bonded until they disconnected), and the BLE ones are closed. */
static void s_forget_all_deauths(void) {
    boot(2);
    uint8_t a[7], b[7]; addr(a, 0); addr(b, 1);
    up(0, false, NULL, 244); alc_auth(0, gen[0], alc_bonded(a), a, 0);
    up(1, false, NULL, 244); alc_auth(1, gen[1], alc_bonded(b), b, 0);
    start(); T_EQ_INT(cmd(1, PC_INFO), PR_OK);
    start(); T_EQ_INT(cmd(0, PC_FORGET_ALL), PR_OK);             /* answered first */
    T_EQ_INT(alc_bond_count(), 0);
    start(); T_CHECK(cmd(1, PC_INFO) != PR_OK);                  /* no longer bonded */
    T_EQ_INT(closes[0], 1); T_EQ_INT(closes[1], 1);
}

/* The LCD's done / failed notices come from what happened to the send (the core reports each ending once), not from
 * guessing by the last percentage: a commit that succeeds is done; a CRC mismatch, an abort, a link loss, the idle
 * timeout are failed. */
static void s_send_outcomes(void) {
    boot(1);
    uint8_t a[7]; addr(a, 0);
    up(0, false, NULL, 244); alc_auth(0, gen[0], alc_bonded(a), a, 0);
    uint8_t id; uint16_t chunk; char name[260];
    for (size_t i = 0; i < 600; i++) design[i] = (uint8_t)(i * 7);
    T_EQ_INT(begin(0, "O1.JEF", 600, pf_crc32(0, design, 600), 0, &id, &chunk), PR_OK);
    for (uint32_t off = 0; off < 600; off += chunk) data(0, id, off, design + off, 600 - off < chunk ? 600 - off : chunk);
    T_EQ_INT(commit(0, id, name), PR_OK);
    T_EQ_INT(sends_ok, 1); T_EQ_INT(sends_failed, 0);
    T_EQ_INT(begin(0, "O2.JEF", 600, 12345, 0, &id, &chunk), PR_OK);   /* wrong CRC */
    for (uint32_t off = 0; off < 600; off += chunk) data(0, id, off, design + off, 600 - off < chunk ? 600 - off : chunk);
    T_EQ_INT(commit(0, id, name), PR_CRC_MISMATCH);
    T_EQ_INT(sends_ok, 1); T_EQ_INT(sends_failed, 1);
    T_EQ_INT(begin(0, "O3.JEF", 600, 0, 0, &id, &chunk), PR_OK);
    fd_now += XFER_IDLE_MS; alc_tick();                                /* idle timeout */
    T_EQ_INT(sends_failed, 2);
    T_EQ_INT(begin(0, "O4.JEF", 600, 0, 0, &id, &chunk), PR_OK);
    alc_down(0, gen[0]);                                               /* link lost */
    T_EQ_INT(sends_failed, 3); T_EQ_INT(sends_ok, 1);
}

/* review-2 Minor: the bond blob (NVS) is rewritten when the LRU order changes, not on every reconnect of the phone
 * that is already the most recent. */
static void s_bond_save_on_change(void) {
    boot(2);
    uint8_t a[7], b[7]; addr(a, 0); addr(b, 1);
    T_CHECK(alc_bonded(a)); int s0 = saves;                       /* a becomes the most recent: saved */
    T_EQ_INT(s0, 1);
    T_CHECK(alc_bonded(a)); T_CHECK(alc_bonded(a)); T_EQ_INT(saves, 1);   /* again and again: no write */
    T_CHECK(alc_bonded(b)); T_EQ_INT(saves, 2);                   /* the order changed */
}

/* Send over BLE: the data characteristic, acks every 4 KiB, a receipt; the disk was away once and is back. */
static void s_send(void) {
    boot(1);
    uint8_t a[7]; addr(a, 0);
    up(0, false, NULL, 244);
    alc_auth(0, gen[0], alc_bonded(a), a, 0);
    for (size_t i = 0; i < sizeof design; i++) design[i] = (uint8_t)(i * 31 + 7);
    uint8_t id; uint16_t chunk;
    T_EQ_INT(begin(0, "EMB/Embf/ROSE.JEF", sizeof design, pf_crc32(0, design, sizeof design), 0, &id, &chunk), PR_OK);
    T_EQ_INT(chunk, 239); T_CHECK(!fd_attached);
    for (uint32_t off = 0; off < sizeof design; off += chunk) {
        data(0, id, off, design + off, sizeof design - off < chunk ? sizeof design - off : chunk);
        fd_now += 5;
        if (off == 0) {                                   /* what the LCD reads while it runs: the file and the bytes */
            alc_view_t v;
            alc_view(&v);
            T_CHECK(v.receiving); T_EQ_INT(v.bonds, 1);
            T_EQ_STR(v.rx_path, "ROSE.JEF");
            T_EQ_INT(v.rx_have, chunk); T_EQ_INT(v.rx_size, sizeof design);
        }
    }
    T_CHECK(T[0].acks >= 7); T_EQ_INT(T[0].ack_have, sizeof design);
    char name[260];
    T_EQ_INT(commit(0, id, name), PR_OK);
    T_EQ_STR(name, "ROSE.JEF"); T_CHECK(fd_exists("EMB/Embf/ROSE.JEF"));
    T_CHECK(fd_attached); T_EQ_INT(fd_detaches, 1); T_EQ_INT(fd_attaches, 1); T_EQ_INT(fd_count_tmp(), 0);
}

/* The machine wrote a moment ago: BUSY_MACHINE, nothing written, the disk never left the machine. */
static void s_send_busy(void) {
    boot(1);
    uint8_t a[7]; addr(a, 0);
    up(0, false, NULL, 244); alc_auth(0, gen[0], alc_bonded(a), a, 0);
    fd_host_write();
    fd_now += 500;
    uint8_t id; uint16_t chunk;
    T_EQ_INT(begin(0, "A.PES", 10, 0, 0, &id, &chunk), PR_BUSY_MACHINE);
    T_EQ_INT(fd_detaches, 0); T_CHECK(fd_attached); T_EQ_INT(fd_count_tmp(), 0); T_CHECK(!fd_exists("A.PES"));
}

/* The link drops mid-send: the disk goes back to the machine, no temp file stays, nothing under the name; a data write
 * still queued from that connection does nothing. */
static void s_link_loss(void) {
    boot(1);
    uint8_t a[7]; addr(a, 0);
    up(0, false, NULL, 244); alc_auth(0, gen[0], alc_bonded(a), a, 0);
    uint8_t id; uint16_t chunk;
    T_EQ_INT(begin(0, "B.JEF", 20000, 0, 0, &id, &chunk), PR_OK);
    data(0, id, 0, design, chunk);
    T_CHECK(!fd_attached); T_EQ_INT(fd_count_tmp(), 1);             /* the temp (no record) */
    uint32_t old = gen[0];
    alc_down(0, old);
    T_CHECK(fd_attached); T_EQ_INT(fd_count_tmp(), 0); T_CHECK(!fd_exists("B.JEF"));
    uint8_t w[20] = { id };
    alc_data(0, old, w, sizeof w);                               /* stale: link gone */
    T_EQ_INT(fd_detaches, fd_attaches);
}

/* LIST paging: a change on the disk between pages makes the old cursor BAD_CURSOR; from the top it works. */
static void s_list_paging(void) {
    boot(1);
    uint8_t a[7]; addr(a, 0);
    up(AL_LINK_WIFI, true, a, 0);
    for (int i = 0; i < 20; i++) { char n[32]; snprintf(n, sizeof n, "F%02d.PES", i); fd_touch(n, "x"); }
    uint8_t cur[8] = { 0 };
    start(); pf_put_str(&W, ""); for (int i = 0; i < 8; i++) pf_put_u8(&W, 0); pf_put_u8(&W, 0);
    T_EQ_INT(cmd(AL_LINK_WIFI, PC_LIST), PR_OK);
    uint32_t g, total; uint8_t count;
    pf_get_u32(&RD, &g); pf_get_u32(&RD, &total); for (int i = 0; i < 8; i++) pf_get_u8(&RD, &cur[i]); pf_get_u8(&RD, &count);
    T_EQ_INT(total, 21); T_EQ_INT(count, 16);                    /* 20 files + EMB */
    fd_gen++;                                                    /* the machine wrote; noticed after its quiet window */
    start(); pf_put_str(&W, ""); for (int i = 0; i < 8; i++) pf_put_u8(&W, cur[i]); pf_put_u8(&W, 0);
    T_EQ_INT(cmd(AL_LINK_WIFI, PC_LIST), PR_BAD_CURSOR);
    start(); pf_put_str(&W, ""); for (int i = 0; i < 8; i++) pf_put_u8(&W, 0); pf_put_u8(&W, 0);
    T_EQ_INT(cmd(AL_LINK_WIFI, PC_LIST), PR_OK);
}

/* A batch DELETE with one missing path: one detach, per-item results, the others gone. */
static void s_batch_delete(void) {
    boot(1);
    uint8_t a[7]; addr(a, 0);
    up(AL_LINK_WIFI, true, a, 0);
    fd_touch("A.PES", "a"); fd_touch("C.PES", "c");
    start(); pf_put_u8(&W, 3); pf_put_str(&W, "A.PES"); pf_put_str(&W, "B.PES"); pf_put_str(&W, "C.PES");
    T_EQ_INT(cmd(AL_LINK_WIFI, PC_DELETE), PR_OK);
    uint32_t g; uint64_t fr; uint8_t r[3];
    pf_get_u32(&RD, &g); pf_get_u64(&RD, &fr); for (int i = 0; i < 3; i++) pf_get_u8(&RD, &r[i]);
    T_EQ_INT(r[0], PR_OK); T_EQ_INT(r[1], PR_NOT_FOUND); T_EQ_INT(r[2], PR_OK);
    T_CHECK(!fd_exists("A.PES")); T_CHECK(!fd_exists("C.PES")); T_EQ_INT(fd_detaches, 1); T_CHECK(fd_attached);
}

/* MOVE with a same-name file in the target: that item is EXISTS, nothing overwritten; the other item moves. */
static void s_move_conflict(void) {
    boot(1);
    uint8_t a[7]; addr(a, 0);
    up(AL_LINK_WIFI, true, a, 0);
    fd_touch("A.JEF", "new"); fd_touch("EMB/Embf/A.JEF", "old"); fd_touch("B.JEF", "b");
    start(); pf_put_u8(&W, 2); pf_put_str(&W, "A.JEF"); pf_put_str(&W, "EMB/Embf");
    pf_put_str(&W, "B.JEF"); pf_put_str(&W, "EMB/Embf");
    T_EQ_INT(cmd(AL_LINK_WIFI, PC_MOVE), PR_OK);
    uint32_t g; uint8_t r[2];
    pf_get_u32(&RD, &g); pf_get_u8(&RD, &r[0]); pf_get_u8(&RD, &r[1]);
    T_EQ_INT(r[0], PR_EXISTS); T_EQ_INT(r[1], PR_OK);
    T_CHECK(fd_exists("A.JEF")); T_CHECK(fd_exists("EMB/Embf/B.JEF")); T_CHECK(!fd_exists("B.JEF"));
    char p[600]; snprintf(p, sizeof p, "%s/EMB/Embf/A.JEF", fd_root);
    FILE *f = fopen(p, "r"); char got[8] = ""; if (f) { fgets(got, sizeof got, f); fclose(f); }
    T_EQ_STR(got, "old");
}

/* Review C1 through the core: the Wi-Fi slot is a Wi-Fi link; key and network setup answer WRONG_LINK there. */
static void s_wifi_refusals(void) {
    boot(1);
    uint8_t a[7]; addr(a, 0);
    up(AL_LINK_WIFI, true, a, 0);
    start(); for (int i = 0; i < 32; i++) pf_put_u8(&W, 0xAA);
    T_EQ_INT(cmd(AL_LINK_WIFI, PC_APP_KEY_SET), PR_WRONG_LINK);
    start(); T_EQ_INT(cmd(AL_LINK_WIFI, PC_FORGET_ALL), PR_WRONG_LINK);
    T_EQ_INT(alc_bond_count(), 1); T_EQ_INT(unpair_alls, 0);
}

/* Review M1: FORGET_ME answers first and deletes the BLE bond after the response went out. */
static void s_forget_me_after_response(void) {
    boot(1);
    uint8_t a[7]; addr(a, 0);
    up(0, false, NULL, 244); alc_auth(0, gen[0], alc_bonded(a), a, 0);
    start(); T_EQ_INT(cmd(0, PC_FORGET_ME), PR_OK);
    T_EQ_INT(unpairs, 1); T_CHECK(sent_at < unpaired_at); T_EQ_INT(alc_bond_count(), 0);
}

/* review-3 minor: FORGET_ME (over BLE) leaves the same bond's open Wi-Fi session authenticated until it drops. After
 * the answer, every other link that stood on that bond loses it too. */
static void s_forget_me_deauths_wifi(void) {
    boot(1);
    uint8_t a[7]; addr(a, 0);
    up(0, false, NULL, 244); alc_auth(0, gen[0], alc_bonded(a), a, 0);
    up(AL_LINK_WIFI, true, a, 0);
    start(); T_EQ_INT(cmd(AL_LINK_WIFI, PC_INFO), PR_OK);
    start(); T_EQ_INT(cmd(0, PC_FORGET_ME), PR_OK);
    start(); T_CHECK(cmd(AL_LINK_WIFI, PC_INFO) != PR_OK);
}

/* Self-attack on 3fb862f: the bond a new BLE pairing evicts (alc_make_room, the path NimBLE takes) must not leave
 * its Wi-Fi session authenticated either. */
static void s_eviction_deauths_wifi(void) {
    boot(PAIR_MAX_BONDS);
    uint8_t a0[7], a1[7], nine[7] = { 1, 7, 7, 7, 7, 7, 7 }, v[7];
    addr(a0, 0); addr(a1, 1);
    T_CHECK(alc_bonded(a0));                                     /* a1 is the least recently used now */
    up(AL_LINK_WIFI, true, a1, 0);
    start(); T_EQ_INT(cmd(AL_LINK_WIFI, PC_INFO), PR_OK);
    alc_window_open();
    uint32_t pk;
    T_CHECK(alc_passkey_start(&pk));
    T_CHECK(alc_make_room(nine, v) && !memcmp(v, a1, 7));
    alc_passkey_result(true, nine, "BLE");
    alc_tick();
    start(); T_CHECK(cmd(AL_LINK_WIFI, PC_INFO) != PR_OK);
}

/* review-4 S4: a second USB APP_KEY_SET replaces the USB bond in place; the Wi-Fi session proven with the old USB key
 * must end, as with FORGET_ME and eviction. */
static bool usb_addr_of(uint8_t out[7]) {
    uint8_t p[7], key[32];
    for (int i = 0; i < PAIR_MAX_BONDS; i++) if (alc_app_key_at(i, p, key) && p[0] == BT_USB_TYPE) { memcpy(out, p, 7); return true; }
    return false;
}
static void s_usb_key_replaced_deauths_wifi(void) {
    boot(1);
    alc_window_open();
    up(AL_LINK_USB, true, NULL, 0);
    start(); for (int i = 0; i < 32; i++) pf_put_u8(&W, (uint8_t)i);
    T_EQ_INT(cmd(AL_LINK_USB, PC_APP_KEY_SET), PR_OK);
    uint8_t old[7]; T_CHECK(usb_addr_of(old));
    up(AL_LINK_WIFI, true, old, 0);
    start(); T_EQ_INT(cmd(AL_LINK_WIFI, PC_INFO), PR_OK);
    alc_window_open();
    start(); for (int i = 0; i < 32; i++) pf_put_u8(&W, (uint8_t)(100 + i));
    T_EQ_INT(cmd(AL_LINK_USB, PC_APP_KEY_SET), PR_OK);
    alc_tick();
    start(); T_CHECK(cmd(AL_LINK_WIFI, PC_INFO) != PR_OK);
}

/* ---- D7: the device shape follows the pairing window ----
 * The refresh task's rule (refresh.c): every tick, want = window open; rp_shape() with the disk gate's verdict says
 * whether to replug now; a replug brings the wanted shape back, and leaving the composite ends the USB link
 * (usb_setup_shape). This is that loop without FreeRTOS. */
static bool cdc_on;
static void shape_tick(bool gate_go) {
    bool want = alc_window_is_open();
    if (rp_shape(want, cdc_on, gate_go) != RP_RUN) return;
    cdc_on = want;
    if (!cdc_on && alc_link(AL_LINK_USB)) alc_down(AL_LINK_USB, gen[AL_LINK_USB]);
}
static void settle(void) { for (int i = 0; i < 3; i++) shape_tick(true); }
static void usb_session_keyed(void) {                            /* the app: key set, then the port closes */
    up(AL_LINK_USB, true, NULL, 0);
    start(); for (int i = 0; i < 32; i++) pf_put_u8(&W, (uint8_t)i);
    T_EQ_INT(cmd(AL_LINK_USB, PC_APP_KEY_SET), PR_OK);
}
enum { OPEN_BOOT, OPEN_BUTTON, OPEN_CMD, N_OPEN };
enum { CLOSE_BOND, CLOSE_USB_DONE, CLOSE_TIMEOUT, CLOSE_SHORT, CLOSE_FACTORY, N_CLOSE };
static void open_by(int how) {
    if (how == OPEN_BOOT) { boot(0); return; }                    /* no bonds: the window opens at boot */
    boot(1);
    T_CHECK(!alc_window_is_open());
    if (how == OPEN_BUTTON) alc_window_open();                    /* 2 s press */
    else { up(0, true, NULL, 182); start(); T_EQ_INT(cmd(0, PC_OPEN_PAIRING), PR_OK); }
}
static void s_shape_paths(void) {
    for (int o = 0; o < N_OPEN; o++) for (int c = 0; c < N_CLOSE; c++) {
        cdc_on = false;                                           /* at rest: mass storage only */
        open_by(o);
        T_CHECK(alc_window_is_open());
        shape_tick(true);
        T_CHECK(cdc_on);                                          /* opening put the CDC channel on the bus */
        switch (c) {
        case CLOSE_BOND: { uint8_t a[7]; addr(a, 5); ble_pair(1, a); break; }
        case CLOSE_USB_DONE: usb_session_keyed(); T_CHECK(alc_window_is_open()); alc_down(AL_LINK_USB, gen[AL_LINK_USB]); break;
        case CLOSE_TIMEOUT: fd_now += PAIR_WINDOW_MS; alc_tick(); break;
        case CLOSE_SHORT: alc_window_close(); break;
        case CLOSE_FACTORY: alc_forget_everything(); break;
        }
        T_CHECK(!alc_window_is_open());
        if (c == CLOSE_USB_DONE) T_CHECK(!alc_link(AL_LINK_USB));
        up(AL_LINK_USB, true, NULL, 0);                           /* a session still standing when the window closes */
        shape_tick(false);                                        /* the machine is writing: the shape waits */
        T_CHECK(cdc_on);
        start(); T_EQ_INT(cmd(AL_LINK_USB, PC_INFO), PR_PAIRING_CLOSED);   /* the protocol is already shut meanwhile */
        settle();
        T_CHECK(!cdc_on);                                         /* no path leaves CDC enumerated after close */
        T_CHECK(!alc_link(AL_LINK_USB));                          /* and the USB link went with it */
    }
}
/* Opening waits for the gate and takes it at the first quiet tick; a window that opens and closes inside the wait
 * never re-enumerates; a USB setup that ended without a key (a probe) leaves the window open. */
static void s_shape_waits_and_probe(void) {
    cdc_on = false;
    boot(1); alc_window_open();
    for (int i = 0; i < 100; i++) shape_tick(false);
    T_CHECK(!cdc_on); T_CHECK(alc_window_is_open());              /* BLE pairing is open at once, the bus waits */
    alc_window_close();
    shape_tick(true);
    T_CHECK(!cdc_on);                                             /* nothing to switch: no replug at all */
    alc_window_open(); settle(); T_CHECK(cdc_on);
    up(AL_LINK_USB, true, NULL, 0); alc_down(AL_LINK_USB, gen[AL_LINK_USB]);
    T_CHECK(alc_window_is_open());                                /* no key stored: not "finished" */
    /* a passkey in progress is never cut off by a short press */
    uint32_t pk; T_CHECK(alc_passkey_start(&pk)); alc_window_close(); T_CHECK(alc_window_is_open());
}

/* A stick with no bonds boots straight into the composite shape (usb_msc_start(applink_boot_window())): the first tick
 * sees window and shape agree and never replugs. With bonds it boots MSC only and also stays. */
static void s_shape_boot(void) {
    boot(0); T_CHECK(alc_window_is_open());
    T_EQ_INT(rp_shape(alc_window_is_open(), true, true), RP_WAIT);
    boot(1); T_CHECK(!alc_window_is_open());
    T_EQ_INT(rp_shape(alc_window_is_open(), false, true), RP_WAIT);
}
int main(void) {
    T_RUN(s_pairing_success); T_RUN(s_pairing_failure_untouched); T_RUN(s_ninth_bond); T_RUN(s_stale_generation);
    T_RUN(s_usb_app_key); T_RUN(s_usb_bond_kept); T_RUN(s_response_not_crossed); T_RUN(s_ble_slots_not_held); T_RUN(s_restart_ends_sends); T_RUN(s_lost_event_ends_link); T_RUN(s_forget_all_deauths); T_RUN(s_send_outcomes); T_RUN(s_bond_save_on_change); T_RUN(s_send); T_RUN(s_send_busy); T_RUN(s_link_loss); T_RUN(s_list_paging);
    T_RUN(s_batch_delete); T_RUN(s_move_conflict); T_RUN(s_wifi_refusals); T_RUN(s_forget_me_after_response);
    T_RUN(s_forget_me_deauths_wifi); T_RUN(s_eviction_deauths_wifi); T_RUN(s_usb_key_replaced_deauths_wifi);
    T_RUN(s_shape_paths); T_RUN(s_shape_waits_and_probe); T_RUN(s_shape_boot);
    T_DONE();
}
