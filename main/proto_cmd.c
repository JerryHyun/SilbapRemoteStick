#include "proto_cmd.h"
#include <string.h>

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
}

static proto_result_t card_ok(const pc_store_t *s) {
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
    pf_put_u8(w, 0);                                         /* pairing window: stage 4 */
    return PR_OK;
}

static proto_result_t do_info(const pc_store_t *s, const pc_link_t *l, pf_wr_t *w) {
    uint64_t total = 0, fr = 0;
    if (card_ok(s) == PR_OK) s->space(s->ctx, &total, &fr);
    pf_put_u8(w, s->card_state ? 1 : 0);
    pf_put_u8(w, s->card_state);
    pf_put_u64(w, total);
    pf_put_u64(w, fr);
    pf_put_u32(w, s->generation(s->ctx));
    pf_put_u8(w, 0);                                         /* bonds: stage 4 */
    pf_put_u8(w, l->u ? 1 : 0);
    pf_put_str(w, "");
    pf_put_u8(w, 0);                                         /* Wi-Fi state: stage 6 */
    return PR_OK;
}

static proto_result_t do_list(const pc_store_t *s, pf_rd_t *r, pf_wr_t *w) {
    char path[PF_PATH_MAX + 1]; uint8_t cur[LS_CURSOR_LEN], flags;
    if (!pf_get_str(r, path, sizeof path)) return PR_BAD_PATH;
    for (int i = 0; i < LS_CURSOR_LEN; i++) if (!pf_get_u8(r, &cur[i])) return PR_BAD_FRAME;
    if (!pf_get_u8(r, &flags) || !pf_rd_done(r)) return PR_BAD_FRAME;
    if (!pf_path_ok(path, true)) return PR_BAD_PATH;
    proto_result_t rc = s->dir_open(s->ctx, path);
    if (rc != PR_OK) return rc;
    rc = ls_page(s->generation(s->ctx), cur, s->dir_next, s->ctx, w);
    s->dir_close(s->ctx);
    return rc;
}

static proto_result_t do_stat(const pc_store_t *s, pf_rd_t *r, pf_wr_t *w) {
    char path[PF_PATH_MAX + 1];
    if (!pf_get_str(r, path, sizeof path) || !pf_rd_done(r)) return PR_BAD_FRAME;
    if (!pf_path_ok(path, false)) return PR_BAD_PATH;
    uint32_t size = 0, t = 0; bool dir = false;
    proto_result_t rc = s->stat(s->ctx, path, &size, &t, &dir);
    if (rc != PR_OK && rc != PR_NOT_FOUND) return rc;
    pf_put_u8(w, rc == PR_OK ? 1 : 0);                       /* "다시 확인": absence is an answer, not an error */
    pf_put_u32(w, rc == PR_OK ? size : 0);
    pf_put_u32(w, rc == PR_OK ? t : 0);
    pf_put_u32(w, s->generation(s->ctx));
    return PR_OK;
}

static proto_result_t do_delete(const pc_store_t *s, pf_rd_t *r, pf_wr_t *w) {
    uint8_t count;
    char paths[PC_DELETE_MAX][PF_PATH_MAX + 1];
    if (!pf_get_u8(r, &count) || count == 0 || count > PC_DELETE_MAX) return PR_BAD_FRAME;
    for (int i = 0; i < count; i++) if (!pf_get_str(r, paths[i], sizeof paths[i])) return PR_BAD_FRAME;
    if (!pf_rd_done(r)) return PR_BAD_FRAME;
    for (int i = 0; i < count; i++) if (!pf_path_ok(paths[i], false)) return PR_BAD_PATH;   /* all or nothing */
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
        !pf_rd_done(r) || onc > 2)
        return PR_BAD_FRAME;
    if (!pf_path_ok(path, false)) return PR_BAD_PATH;
    xfer_drop(s, l);                                         /* a new BEGIN ends the old transfer (7.3) */
    pc_upload_t *u = NULL;
    proto_result_t rc = s->up_begin(s->ctx, path, size, onc, &u);
    if (rc != PR_OK) return rc;
    l->u = u;
    l->next_id = (uint8_t)(l->next_id == 255 ? 1 : l->next_id + 1);   /* never 0 */
    xfer_begin(&l->x, l->next_id, size, crc, now);
    strcpy(l->path, path);
    uint32_t chunk = l->mtu_payload > 5 ? (uint32_t)l->mtu_payload - 5 : PC_MAX_CHUNK;
    pf_put_u8(w, l->x.id);
    pf_put_u16(w, (uint16_t)chunk);
    pf_put_u16(w, (uint16_t)PC_WINDOW);
    pf_put_u32(w, 0);                                        /* no resume across links (5.5) */
    return PR_OK;
}

static bool live(const pc_link_t *l, uint8_t id) { return l->u && l->x.state != XS_IDLE && l->x.id == id; }

static proto_result_t do_send_status(pc_link_t *l, pf_rd_t *r, pf_wr_t *w) {
    uint8_t id;
    if (!pf_get_u8(r, &id) || !pf_rd_done(r)) return PR_BAD_FRAME;
    if (!live(l, id)) return PR_XFER_UNKNOWN;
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
        if (rc != PR_OK) { *err = rc; xfer_drop(s, l); return false; }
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
    if (!pf_get_u8(r, &id) || !pf_rd_done(r)) return PR_BAD_FRAME;
    if (!live(l, id)) return PR_XFER_UNKNOWN;
    proto_result_t rc = xfer_check(&l->x);
    if (rc == PR_XFER_INCOMPLETE) { pf_put_u32(w, l->x.have); return rc; }   /* the transfer stays */
    if (rc != PR_OK) { xfer_drop(s, l); return rc; }        /* CRC_MISMATCH: nothing appears under the name */
    char stored[PF_PATH_MAX + 16];
    rc = s->up_commit(s->ctx, l->u, stored, sizeof stored);  /* ends the upload either way */
    l->u = NULL;
    uint32_t size = l->x.size, crc = l->x.crc_have;
    xfer_init(&l->x);
    if (rc != PR_OK) return rc;
    pf_put_str(w, stored);
    pf_put_u32(w, size);
    pf_put_u32(w, crc);
    pf_put_u32(w, s->generation(s->ctx));
    return PR_OK;
}

static proto_result_t do_send_abort(const pc_store_t *s, pc_link_t *l, pf_rd_t *r) {
    uint8_t id;
    if (!pf_get_u8(r, &id) || !pf_rd_done(r)) return PR_BAD_FRAME;
    if (!live(l, id)) return PR_XFER_UNKNOWN;
    xfer_drop(s, l);
    return PR_OK;
}

size_t pc_handle(const pc_store_t *s, pc_link_t *l, const uint8_t *req, size_t n, uint32_t now, uint8_t *out,
                 size_t cap) {
    if (cap < PF_HDR + PF_MAX_BODY) return 0;
    pf_frame_t f;
    memset(&f, 0, sizeof f);
    proto_result_t rc = pf_decode(req, n, &f, NULL);
    pf_wr_t w;
    pf_wr_init(&w, out + PF_HDR, PF_MAX_BODY);
    if (rc == PR_OK && (f.op & PF_OP_RESPONSE || f.op == PF_OP_NOTIFY || f.status)) rc = PR_BAD_FRAME;
    if (rc == PR_OK && f.op != PC_HELLO && !l->authed) rc = PR_NOT_PAIRED;
    if (rc == PR_OK && f.op != PC_HELLO && f.op != PC_INFO && f.op != PC_SEND_STATUS && f.op != PC_SEND_ABORT)
        rc = card_ok(s);
    if (rc == PR_OK) {
        pf_rd_t r;
        pf_rd_init(&r, f.body, f.len);
        switch (f.op) {
        case PC_HELLO:       rc = do_hello(s, &r, &w); break;
        case PC_INFO:        rc = pf_rd_done(&r) ? do_info(s, l, &w) : PR_BAD_FRAME; break;
        case PC_LIST:        rc = do_list(s, &r, &w); break;
        case PC_STAT:        rc = do_stat(s, &r, &w); break;
        case PC_DELETE:      rc = do_delete(s, &r, &w); break;
        case PC_SEND_BEGIN:  rc = do_send_begin(s, l, &r, &w, now); break;
        case PC_SEND_STATUS: rc = do_send_status(l, &r, &w); break;
        case PC_SEND_CHUNK:  rc = do_send_chunk(s, l, &r, &w, now); break;
        case PC_SEND_COMMIT: rc = do_send_commit(s, l, &r, &w); break;
        case PC_SEND_ABORT:  rc = do_send_abort(s, l, &r); break;
        default:             rc = PR_UNSUPPORTED; break;
        }
    }
    /* An error answer carries a body only where 5.3/5.4 define one (VERSION: the stick's version; INCOMPLETE: the
     * contiguous offset); everything a failed handler half-wrote is dropped. */
    bool keep = rc == PR_OK || rc == PR_VERSION || rc == PR_XFER_INCOMPLETE;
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
