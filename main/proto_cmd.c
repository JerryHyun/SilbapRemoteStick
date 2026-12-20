#include "proto_cmd.h"
#include <stdio.h>
#include <string.h>

static const pc_link_t *s_writer;
const pc_link_t *pc_writer(void) { return s_writer; }
void pc_reset(void) { s_writer = NULL; }
static bool other_writer(const pc_link_t *l) { return s_writer && s_writer != l; }

void pc_link_init(pc_link_t *l, bool authed, uint16_t mtu_payload) {
    memset(l, 0, sizeof *l);
    l->authed = authed;
    l->mtu_payload = mtu_payload;
    xfer_init(&l->x);
}

/* Ends the link's transfer, if any: temp file deleted, disk given back (the store's abort does both). */
static void xfer_drop(const pc_store_t *s, pc_link_t *l) {
    if (l->u) s->up_abort(s->ctx, l->u);
    l->u = NULL;
    xfer_init(&l->x);
    if (s_writer == l) s_writer = NULL;
}

static proto_result_t card_ok(const pc_store_t *s) {
    if (s->disk_kind == 2) return PR_OK;
    if (s->card_state == 0) return PR_NO_CARD;
    if (s->card_state == 7) return PR_CARD_ERROR;
    return s->card_state == 1 ? PR_OK : PR_CARD_NEEDS_PREP;
}

static proto_result_t do_hello(const pc_store_t *s, pf_rd_t *r, pf_wr_t *w) {
    uint8_t lo, hi; uint32_t caps; char platform[33];
    if (!pf_get_u8(r, &lo) || !pf_get_u8(r, &hi) || !pf_get_u32(r, &caps) || !pf_get_str(r, platform, sizeof platform))
        return PR_BAD_FRAME;
    (void)caps;
    if (PROTO_VERSION < lo || PROTO_VERSION > hi) {
        pf_put_u8(w, PROTO_VERSION);                         /* tell the app what this stick speaks */
        return PR_VERSION;
    }
    pf_put_u8(w, PROTO_VERSION);
    pf_put_u32(w, PC_CAPS);
    pf_put_str(w, s->fw_version ? s->fw_version : "");
    pf_put_str(w, s->stick_id ? s->stick_id : "");
    pf_put_u8(w, s->colour);
    pf_put_str(w, s->name ? s->name : "");
    pf_put_u8(w, s->window_open && s->window_open(s->ctx) ? 1 : 0);
    return PR_OK;
}

/* Path lists of DELETE and MOVE: commands are handled one at a time on the protocol task, so one pair serves both (RAM
 * budget). */
static char s_path_a[PC_DELETE_MAX][PF_PATH_MAX + 1], s_path_b[PC_DELETE_MAX][PF_PATH_MAX + 1];

static proto_result_t do_info(const pc_store_t *s, const pc_link_t *l, pf_wr_t *w) {
    uint64_t total = 0, fr = 0;
    if (card_ok(s) == PR_OK) s->space(s->ctx, &total, &fr);
    pf_put_u8(w, s->disk_kind ? s->disk_kind : (s->card_state ? 1 : 0));
    pf_put_u8(w, s->card_state);
    pf_put_u64(w, total);
    pf_put_u64(w, fr);
    pf_put_u32(w, s->generation(s->ctx));
    pf_put_u8(w, s->bond_count ? s->bond_count(s->ctx) : 0);
    pf_put_u8(w, other_writer(l) ? 1 : 0);
    char dg[48] = "";
    if (!other_writer(l) && s->diag) s->diag(dg, sizeof dg);   /* the busy platform's slot is free unless another device sends */
    pf_put_str(w, dg);
    pf_put_u8(w, s->wifi_state ? s->wifi_state(s->ctx) : 0);
    pf_put_u8(w, s->wifi_reason ? s->wifi_reason(s->ctx) : 0);
    return PR_OK;
}

static proto_result_t do_list(const pc_store_t *s, pf_rd_t *r, pf_wr_t *w) {
    char path[PF_PATH_MAX + 1]; uint8_t cur[LS_CURSOR_LEN], flags;
    if (!pf_get_str(r, path, sizeof path)) return PR_BAD_FRAME;
    for (int i = 0; i < LS_CURSOR_LEN; i++) if (!pf_get_u8(r, &cur[i])) return PR_BAD_FRAME;
    if (!pf_get_u8(r, &flags) || !pf_rd_ok(r) || flags != 0) return PR_BAD_FRAME;
    if (!pf_path_ok(path, true)) return PR_BAD_PATH;
    proto_result_t rc = s->dir_open(s->ctx, path);
    if (rc != PR_OK) return rc;
    rc = ls_page(s->generation(s->ctx), cur, s->dir_next, s->ctx, w);
    s->dir_close(s->ctx);
    return rc;
}

static proto_result_t do_stat(const pc_store_t *s, pf_rd_t *r, pf_wr_t *w) {
    char path[PF_PATH_MAX + 1];
    if (!pf_get_str(r, path, sizeof path) || !pf_rd_ok(r)) return PR_BAD_FRAME;
    if (!pf_path_ok(path, false)) return PR_BAD_PATH;
    uint32_t size = 0; bool dir = false;
    proto_result_t rc = s->stat(s->ctx, path, &size, &dir);
    if (rc != PR_OK && rc != PR_NOT_FOUND) return rc;
    pf_put_u8(w, rc == PR_OK ? 1 : 0);                       /* "다시 확인": absence is an answer, not an error */
    pf_put_u32(w, rc == PR_OK ? size : 0);
    pf_put_u32(w, s->generation(s->ctx));
    return PR_OK;
}

static proto_result_t do_delete(const pc_store_t *s, const pc_link_t *l, pf_rd_t *r, pf_wr_t *w) {
    uint8_t count;
    char (*paths)[PF_PATH_MAX + 1] = s_path_a;               /* 2 KiB: off the protocol task's 6 KiB stack */
    if (!pf_get_u8(r, &count) || count == 0 || count > PC_DELETE_MAX) return PR_BAD_FRAME;
    for (int i = 0; i < count; i++) if (!pf_get_str(r, paths[i], sizeof paths[i])) return PR_BAD_FRAME;
    if (!pf_rd_ok(r)) return PR_BAD_FRAME;
    for (int i = 0; i < count; i++) if (!pf_path_ok(paths[i], false)) return PR_BAD_PATH;   /* all or nothing */
    if (other_writer(l)) return PR_BUSY_OTHER_DEVICE;
    proto_result_t rc = s->claim(s->ctx);                    /* one detach for the whole batch */
    if (rc != PR_OK) return rc;
    uint8_t res[PC_DELETE_MAX];
    for (int i = 0; i < count; i++) res[i] = (uint8_t)s->remove(s->ctx, paths[i]);
    s->release(s->ctx);
    uint64_t total = 0, fr = 0;
    s->space(s->ctx, &total, &fr);
    pf_put_u32(w, s->generation(s->ctx));
    pf_put_u64(w, fr);
    for (int i = 0; i < count; i++) pf_put_u8(w, res[i]);
    return PR_OK;
}

static proto_result_t do_send_begin(const pc_store_t *s, pc_link_t *l, pf_rd_t *r, pf_wr_t *w, uint32_t now) {
    char path[PF_PATH_MAX + 1]; uint32_t size, crc; uint8_t onc;
    if (!pf_get_str(r, path, sizeof path) || !pf_get_u32(r, &size) || !pf_get_u32(r, &crc) || !pf_get_u8(r, &onc) ||
        !pf_rd_ok(r) || onc > 2)
        return PR_BAD_FRAME;
    if (!pf_path_ok(path, false)) return PR_BAD_PATH;
    xfer_drop(s, l);                                         /* a new BEGIN ends the old transfer (7.3) */
    if (other_writer(l)) return PR_BUSY_OTHER_DEVICE;
    pc_upload_t *u = NULL;
    proto_result_t rc = s->up_begin(s->ctx, path, size, onc, &u);
    if (rc != PR_OK) return rc;
    l->u = u;
    s_writer = l;
    l->next_id = (uint8_t)(l->next_id == 255 ? 1 : l->next_id + 1);   /* never 0 */
    l->ended_err = PR_OK;
    xfer_begin(&l->x, l->next_id, size, crc, now);
    strcpy(l->path, path);
    /* BLE: one Data write is xfer id + offset + bytes and may not exceed the 512-byte attribute limit (review I9) */
    uint32_t pl = l->mtu_payload > PC_ATT_MAX ? PC_ATT_MAX : l->mtu_payload;
    uint32_t chunk = pl > 5 ? pl - 5 : PC_MAX_CHUNK;
    pf_put_u8(w, l->x.id);
    pf_put_u16(w, (uint16_t)chunk);
    pf_put_u16(w, (uint16_t)PC_WINDOW);
    pf_put_u32(w, 0);                                        /* no resume across links (5.5) */
    return PR_OK;
}

/* The receipt (protocol.md 4.3): stored folder, stored name, original name, name changed, reason, size, CRC. */
static void put_receipt(pf_wr_t *w, const pc_receipt_t *r, uint32_t size, uint32_t crc) {
    pf_put_str(w, r->folder);
    pf_put_str(w, r->name);
    pf_put_str(w, r->original);
    pf_put_u8(w, r->reason ? 1 : 0);
    pf_put_u8(w, r->reason);
    pf_put_u32(w, size);
    pf_put_u32(w, crc);
}

static bool live(const pc_link_t *l, uint8_t id) { return l->u && l->x.state != XS_IDLE && l->x.id == id; }
/* Not live: XFER_UNKNOWN, or the card error that ended this id. */
static proto_result_t gone(const pc_link_t *l, uint8_t id) {
    return l->ended_err != PR_OK && l->ended_id == id ? l->ended_err : PR_XFER_UNKNOWN;
}

static proto_result_t do_send_status(pc_link_t *l, pf_rd_t *r, pf_wr_t *w) {
    uint8_t id;
    if (!pf_get_u8(r, &id) || !pf_rd_ok(r)) return PR_BAD_FRAME;
    if (!live(l, id)) return gone(l, id);
    pf_put_u32(w, l->x.have);
    pf_put_u8(w, (uint8_t)l->x.state);
    return PR_OK;
}

/* Writes the new part of a chunk; a card error or an over-long chunk ends the transfer. Returns the ack decision. */
static bool chunk(const pc_store_t *s, pc_link_t *l, uint32_t off, const uint8_t *data, uint32_t n, uint32_t now,
                  proto_result_t *err) {
    uint32_t to = 0, tn = 0;
    *err = PR_OK;
    switch (xfer_chunk(&l->x, off, data, n, now, &to, &tn)) {
    case XC_TAKE: {
        proto_result_t rc = s->up_write(s->ctx, l->u, data + (to - off), tn);
        if (rc != PR_OK) { *err = rc; l->ended_id = l->x.id; l->ended_err = rc; xfer_drop(s, l); return false; }
        return xfer_ack_due(&l->x, false);
    }
    case XC_GAP: return xfer_ack_due(&l->x, true);
    case XC_DUP: return false;
    case XC_TOO_LONG: *err = PR_BAD_FRAME; xfer_drop(s, l); return false;
    default: *err = PR_XFER_UNKNOWN; return false;
    }
}

static proto_result_t do_send_chunk(const pc_store_t *s, pc_link_t *l, pf_rd_t *r, pf_wr_t *w, uint32_t now) {
    uint8_t id; uint32_t off;
    if (!pf_get_u8(r, &id) || !pf_get_u32(r, &off)) return PR_BAD_FRAME;
    if (!live(l, id)) return PR_XFER_UNKNOWN;
    uint32_t n = (uint32_t)(r->n - r->at);
    proto_result_t err;
    (void)chunk(s, l, off, r->p + r->at, n, now, &err);
    if (err != PR_OK) return err;
    pf_put_u32(w, l->x.have);                                /* every chunk frame is answered with the offset */
    return PR_OK;
}

static proto_result_t do_send_commit(const pc_store_t *s, pc_link_t *l, pf_rd_t *r, pf_wr_t *w) {
    uint8_t id;
    if (!pf_get_u8(r, &id) || !pf_rd_ok(r)) return PR_BAD_FRAME;
    if (!live(l, id)) return gone(l, id);
    proto_result_t rc = xfer_check(&l->x);
    if (rc == PR_XFER_INCOMPLETE) { pf_put_u32(w, l->x.have); return rc; }   /* the transfer stays */
    if (rc != PR_OK) { xfer_drop(s, l); return rc; }        /* CRC_MISMATCH: nothing appears under the name */
    static pc_receipt_t rcpt;                                /* one protocol task; keeps ~600 B off its stack */
    uint32_t size = l->x.size, crc = l->x.crc_have;
    rc = s->up_commit(s->ctx, l->u, size, crc, &rcpt);       /* ends the upload either way */
    l->u = NULL;
    if (s_writer == l) s_writer = NULL;
    xfer_init(&l->x);
    if (rc != PR_OK) return rc;
    put_receipt(w, &rcpt, size, crc);
    return PR_OK;
}

static proto_result_t do_send_abort(const pc_store_t *s, pc_link_t *l, pf_rd_t *r) {
    uint8_t id;
    if (!pf_get_u8(r, &id) || !pf_rd_ok(r)) return PR_BAD_FRAME;
    if (!live(l, id)) return PR_XFER_UNKNOWN;
    xfer_drop(s, l);
    return PR_OK;
}

static proto_result_t do_move(const pc_store_t *s, const pc_link_t *l, pf_rd_t *r, pf_wr_t *w) {
    uint8_t count;
    char (*from)[PF_PATH_MAX + 1] = s_path_a, (*to)[PF_PATH_MAX + 1] = s_path_b;
    if (!s->move) return PR_UNSUPPORTED;
    if (!pf_get_u8(r, &count) || count == 0 || count > PC_DELETE_MAX) return PR_BAD_FRAME;
    for (int i = 0; i < count; i++)
        if (!pf_get_str(r, from[i], sizeof from[i]) || !pf_get_str(r, to[i], sizeof to[i])) return PR_BAD_FRAME;
    if (!pf_rd_ok(r)) return PR_BAD_FRAME;
    for (int i = 0; i < count; i++) if (!pf_path_ok(from[i], false) || !pf_path_ok(to[i], true)) return PR_BAD_PATH;
    if (other_writer(l)) return PR_BUSY_OTHER_DEVICE;
    proto_result_t rc = s->claim(s->ctx);                    /* one detach for the batch */
    if (rc != PR_OK) return rc;
    uint8_t res[PC_DELETE_MAX];
    for (int i = 0; i < count; i++) res[i] = (uint8_t)s->move(s->ctx, from[i], to[i]);
    s->release(s->ctx);
    pf_put_u32(w, s->generation(s->ctx));
    for (int i = 0; i < count; i++) pf_put_u8(w, res[i]);
    return PR_OK;
}

/* TEST_FILE: the stick writes TEST.TXT itself through the same upload path. An older TEST.TXT of the stick's (same
 * size as the text) is replaced; any other file of that name is the person's and stays: the test file is numbered
 * instead (review-2 Minor). */
static proto_result_t do_test_file(const pc_store_t *s, const pc_link_t *l, pf_rd_t *r, pf_wr_t *w) {
    char dir[PF_PATH_MAX + 1], path[PF_PATH_MAX + 16];
    if (!pf_get_str(r, dir, sizeof dir) || !pf_rd_ok(r)) return PR_BAD_FRAME;
    if (!pf_path_ok(dir, true)) return PR_BAD_PATH;
    if (other_writer(l)) return PR_BUSY_OTHER_DEVICE;
    if (l->u) return PR_BUSY_STICK;                          /* its own send is open: one upload at a time */
    snprintf(path, sizeof path, "%s%s%s", dir, dir[0] ? "/" : "", PC_TEST_NAME);
    if (!pf_path_ok(path, false)) return PR_BAD_PATH;
    static const char text[] = PC_TEST_TEXT;
    uint32_t n = sizeof text - 1, crc = pf_crc32(0, text, n);
    uint32_t have_sz = 0; bool is_dir = false;
    uint8_t onc = s->stat(s->ctx, path, &have_sz, &is_dir) == PR_OK && (is_dir || have_sz != n) ? 2 : 1;
    pc_upload_t *u = NULL;
    proto_result_t rc = s->up_begin(s->ctx, path, n, onc, &u);
    if (rc != PR_OK) return rc;
    rc = s->up_write(s->ctx, u, (const uint8_t *)text, n);
    if (rc != PR_OK) { s->up_abort(s->ctx, u); return rc; }
    static pc_receipt_t rcpt;
    rc = s->up_commit(s->ctx, u, n, crc, &rcpt);
    if (rc != PR_OK) return rc;
    put_receipt(w, &rcpt, n, crc);
    return PR_OK;
}

static proto_result_t do_device(const pc_store_t *s, pc_link_t *l, uint8_t op, pf_rd_t *r, pf_wr_t *w) {
    switch (op) {
    case PC_IDENTIFY:
        if (!s->identify || !pf_rd_ok(r)) return s->identify ? PR_BAD_FRAME : PR_UNSUPPORTED;
        s->identify(s->ctx);
        return PR_OK;
    case PC_RENAME: {
        char name[PC_NAME_MAX + 1];
        if (!s->set_name) return PR_UNSUPPORTED;
        if (!pf_get_str(r, name, sizeof name) || !pf_rd_ok(r)) return PR_BAD_FRAME;
        return s->set_name(s->ctx, name);
    }
    case PC_OPEN_PAIRING:
        if (!s->open_pairing) return PR_UNSUPPORTED;
        if (!pf_rd_ok(r)) return PR_BAD_FRAME;
        pf_put_u16(w, s->open_pairing(s->ctx));
        return PR_OK;
    case PC_FORGET_ME:
        if (!s->forget_me) return PR_UNSUPPORTED;
        return pf_rd_ok(r) ? s->forget_me(s->ctx, l->peer) : PR_BAD_FRAME;
    case PC_FORGET_ALL:
        if (!s->forget_all) return PR_UNSUPPORTED;
        return pf_rd_ok(r) ? s->forget_all(s->ctx) : PR_BAD_FRAME;
    case PC_WIFI_SET: {
        char ssid[33], pw[65];
        if (!s->wifi_set) return PR_UNSUPPORTED;
        if (!pf_get_str(r, ssid, sizeof ssid) || !pf_get_str(r, pw, sizeof pw) || !pf_rd_ok(r)) return PR_BAD_FRAME;
        size_t pl = strlen(pw);
        if (!ssid[0] || (pl && (pl < 8 || pl > 64))) return PR_BAD_FRAME;
        return s->wifi_set(s->ctx, ssid, pw);
    }
    case PC_WIFI_ENABLE: {
        uint8_t on;
        if (!s->wifi_enable) return PR_UNSUPPORTED;
        if (!pf_get_u8(r, &on) || !pf_rd_ok(r)) return PR_BAD_FRAME;
        pf_put_u8(w, s->wifi_enable(s->ctx, on != 0));
        return PR_OK;
    }
    case PC_APP_KEY_SET: {
        uint8_t key[32];
        if (!s->app_key_set) return PR_UNSUPPORTED;
        for (int i = 0; i < 32; i++) if (!pf_get_u8(r, &key[i])) return PR_BAD_FRAME;
        if (!pf_rd_ok(r)) return PR_BAD_FRAME;
        proto_result_t rc = s->app_key_set(s->ctx, l->peer, key);
        memset(key, 0, sizeof key);
        return rc;
    }
    case PC_CARD_STATE: {
        uint64_t cb = 0, eb = 0; uint8_t prof = 0;
        if (!pf_rd_ok(r)) return PR_BAD_FRAME;
        if (s->card_info) (void)s->card_info(s->ctx, &cb, &eb, &prof);
        pf_put_u8(w, s->card_state);
        pf_put_u64(w, cb);
        pf_put_u64(w, eb);
        pf_put_u8(w, prof);
        return PR_OK;
    }
    case PC_CARD_PREPARE: {
        uint8_t prof, erase; uint32_t confirm; pc_exists_t ex = { 0, 0, 0 };
        if (!s->card_prepare) return PR_UNSUPPORTED;
        if (!pf_get_u8(r, &prof) || !pf_get_u32(r, &confirm) || !pf_get_u8(r, &erase) || !pf_rd_ok(r) || prof > 1 ||
            erase > 1)
            return PR_BAD_FRAME;
        if (other_writer(l)) return PR_BUSY_OTHER_DEVICE;
        if (l->u || s_writer == l) return PR_BUSY_STICK;          /* its own send is open (review-2 I8) */
        proto_result_t rc = s->card_prepare(s->ctx, prof, confirm, erase != 0, &ex);
        if (rc == PR_OK) pf_put_u8(w, s->card_state);
        if (rc == PR_EXISTS) { pf_put_u32(w, ex.files); pf_put_u32(w, ex.dirs); pf_put_u8(w, ex.flags); }
        return rc;
    }
    case PC_READ_TEST: {
        uint8_t start;
        if (!s->read_test) return PR_UNSUPPORTED;
        if (!pf_get_u8(r, &start) || !pf_rd_ok(r)) return PR_BAD_FRAME;
        pf_put_u8(w, s->read_test(s->ctx, start != 0));
        return PR_OK;
    }
    default:
        return PR_UNSUPPORTED;
    }
}

size_t pc_handle(const pc_store_t *s, pc_link_t *l, const uint8_t *req, size_t n, uint32_t now, uint8_t *out,
                 size_t cap) {
    if (cap < PF_HDR + PF_MAX_BODY) return 0;
    pf_frame_t f;
    memset(&f, 0, sizeof f);
    proto_result_t rc = pf_decode(req, n, &f, NULL);
    pf_wr_t w;
    pf_wr_init(&w, out + PF_HDR, PF_MAX_BODY);
    if (rc == PR_VERSION) pf_put_u8(&w, PROTO_VERSION);      /* protocol.md 2: VERSION carries the stick's version */
    if (rc == PR_OK && (f.op & PF_OP_RESPONSE || f.op == PF_OP_NOTIFY || f.status)) rc = PR_BAD_FRAME;
    bool window = s->window_open && s->window_open(s->ctx);
    if (rc == PR_OK && f.op != PC_HELLO && !l->authed && !(f.op == PC_IDENTIFY && window))
        rc = f.op == PC_IDENTIFY ? PR_PAIRING_CLOSED : PR_NOT_PAIRED;
    if (rc == PR_OK && l->kind == PC_LINK_USB && !window) rc = PR_PAIRING_CLOSED;   /* the cable channel: window only */
    /* The cable only hands over the Wi-Fi details (owner, 2026-12-18): what setup needs to finish and to read the join
     * state. Card commands and every file command go over Bluetooth or Wi-Fi. */
    if (rc == PR_OK && l->kind == PC_LINK_USB && f.op != PC_HELLO && f.op != PC_INFO && f.op != PC_APP_KEY_SET &&
        f.op != PC_WIFI_SET && f.op != PC_WIFI_ENABLE)
        rc = PR_WRONG_LINK;
    /* Wi-Fi frames are authenticated (per-frame HMAC tag, counters, per-session key: wifi_session.h), not encrypted: a
     * new app key or Wi-Fi password would cross the LAN in clear, so those need the physical or encrypted link
     * (review C1, protocol.md 3.2). CARD_PREPARE is allowed: a forged or replayed frame cannot pass the tag. */
    if (rc == PR_OK && l->kind == PC_LINK_WIFI &&
        (f.op == PC_APP_KEY_SET || f.op == PC_WIFI_SET || f.op == PC_FORGET_ALL || f.op == PC_OPEN_PAIRING))
        rc = PR_WRONG_LINK;
    bool file_op = f.op == PC_LIST || f.op == PC_STAT || f.op == PC_DELETE || f.op == PC_MOVE ||
                   f.op == PC_SEND_BEGIN || f.op == PC_SEND_CHUNK || f.op == PC_SEND_COMMIT || f.op == PC_TEST_FILE;
    if (rc == PR_OK && file_op) rc = card_ok(s);
    if (rc == PR_OK) {
        pf_rd_t r;
        pf_rd_init(&r, f.body, f.len);
        switch (f.op) {
        case PC_HELLO:       rc = do_hello(s, &r, &w); break;
        case PC_INFO:        rc = pf_rd_ok(&r) ? do_info(s, l, &w) : PR_BAD_FRAME; break;
        case PC_LIST:        rc = do_list(s, &r, &w); break;
        case PC_STAT:        rc = do_stat(s, &r, &w); break;
        case PC_DELETE:      rc = do_delete(s, l, &r, &w); break;
        case PC_MOVE:        rc = do_move(s, l, &r, &w); break;
        case PC_TEST_FILE:   rc = do_test_file(s, l, &r, &w); break;
        case PC_SEND_BEGIN:  rc = do_send_begin(s, l, &r, &w, now); break;
        case PC_SEND_STATUS: rc = do_send_status(l, &r, &w); break;
        case PC_SEND_CHUNK:  rc = do_send_chunk(s, l, &r, &w, now); break;
        case PC_SEND_COMMIT: rc = do_send_commit(s, l, &r, &w); break;
        case PC_SEND_ABORT:  rc = do_send_abort(s, l, &r); break;
        default:             rc = do_device(s, l, f.op, &r, &w); break;
        }
    }
    /* An error answer carries a body only where 5.3/5.4 define one (VERSION: the stick's version; INCOMPLETE: the
     * contiguous offset; CARD_PREPARE's EXISTS: the counts); everything a failed handler half-wrote is dropped. */
    bool keep = rc == PR_OK || rc == PR_VERSION || rc == PR_XFER_INCOMPLETE || (rc == PR_EXISTS && f.op == PC_CARD_PREPARE);
    if (w.bad) { rc = PR_INTERNAL; keep = false; }
    uint16_t len = keep ? (uint16_t)w.at : 0;
    uint8_t op = (uint8_t)((n >= 2 ? req[1] : 0) | PF_OP_RESPONSE);
    uint16_t seq = n >= 4 ? (uint16_t)(req[2] | req[3] << 8) : 0;
    return pf_encode_hdr(out, cap, op, seq, (uint8_t)rc, 0, len);
}

bool pc_data(const pc_store_t *s, pc_link_t *l, const uint8_t *data, size_t n, uint32_t now) {
    if (n < 5) return false;
    uint8_t id = data[0];
    uint32_t off = (uint32_t)data[1] | (uint32_t)data[2] << 8 | (uint32_t)data[3] << 16 | (uint32_t)data[4] << 24;
    if (!live(l, id)) return false;                          /* stale writes after an abort are dropped */
    proto_result_t err;
    return chunk(s, l, off, data + 5, (uint32_t)(n - 5), now, &err);
}

bool pc_tick(const pc_store_t *s, pc_link_t *l, uint32_t now) {
    if (!l->u || !xfer_expired(&l->x, now)) return false;
    xfer_drop(s, l);
    return true;
}

void pc_link_end(const pc_store_t *s, pc_link_t *l) { xfer_drop(s, l); }
