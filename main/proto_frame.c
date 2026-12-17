#include "proto_frame.h"
#include <string.h>

proto_result_t pf_decode(const uint8_t *buf, size_t n, pf_frame_t *f, size_t *used) {
    if (!buf || !f || n < PF_HDR) return PR_BAD_FRAME;
    f->ver = buf[0];
    f->op = buf[1];
    f->seq = (uint16_t)(buf[2] | buf[3] << 8);
    f->status = buf[4];
    f->flags = buf[5];
    f->len = (uint16_t)(buf[6] | buf[7] << 8);
    f->body = buf + PF_HDR;
    if (f->ver != PROTO_VERSION) return PR_VERSION;          /* the layout below may mean something else */
    if (f->len > PF_MAX_BODY || (size_t)f->len > n - PF_HDR) return PR_BAD_FRAME;
    /* flag bits we do not know are ignored (protocol.md 2); this stick sends them as 0 */
    if (used) *used = PF_HDR + (size_t)f->len;
    return PR_OK;
}

size_t pf_encode_hdr(uint8_t *out, size_t cap, uint8_t op, uint16_t seq, uint8_t status, uint8_t flags, uint16_t len) {
    if (!out || len > PF_MAX_BODY || cap < PF_HDR + (size_t)len) return 0;
    out[0] = PROTO_VERSION;
    out[1] = op;
    out[2] = (uint8_t)seq;
    out[3] = (uint8_t)(seq >> 8);
    out[4] = status;
    out[5] = flags;
    out[6] = (uint8_t)len;
    out[7] = (uint8_t)(len >> 8);
    return PF_HDR + (size_t)len;
}

void pf_rd_init(pf_rd_t *r, const uint8_t *p, size_t n) { r->p = p; r->n = p ? n : 0; r->at = 0; r->bad = false; }

static bool take(pf_rd_t *r, size_t k, const uint8_t **q) {
    if (r->bad || k > r->n - r->at) { r->bad = true; return false; }
    *q = r->p + r->at;
    r->at += k;
    return true;
}
static uint64_t le(const uint8_t *q, int k) {
    uint64_t v = 0;
    for (int i = k - 1; i >= 0; i--) v = v << 8 | q[i];
    return v;
}
bool pf_get_u8(pf_rd_t *r, uint8_t *v)   { const uint8_t *q; if (!take(r, 1, &q)) return false; *v = q[0]; return true; }
bool pf_get_u16(pf_rd_t *r, uint16_t *v) { const uint8_t *q; if (!take(r, 2, &q)) return false; *v = (uint16_t)le(q, 2); return true; }
bool pf_get_u32(pf_rd_t *r, uint32_t *v) { const uint8_t *q; if (!take(r, 4, &q)) return false; *v = (uint32_t)le(q, 4); return true; }
bool pf_get_u64(pf_rd_t *r, uint64_t *v) { const uint8_t *q; if (!take(r, 8, &q)) return false; *v = le(q, 8); return true; }

bool pf_get_str(pf_rd_t *r, char *out, size_t cap) {
    uint8_t len;
    const uint8_t *q;
    if (!pf_get_u8(r, &len) || !take(r, len, &q)) return false;
    if ((size_t)len + 1 > cap || memchr(q, 0, len)) { r->bad = true; return false; }
    memcpy(out, q, len);
    out[len] = 0;
    return true;
}

bool pf_rd_done(const pf_rd_t *r) { return !r->bad && r->at == r->n; }
bool pf_rd_ok(const pf_rd_t *r) { return !r->bad; }

void pf_wr_init(pf_wr_t *w, uint8_t *p, size_t cap) { w->p = p; w->cap = p ? cap : 0; w->at = 0; w->bad = false; }

static bool room(pf_wr_t *w, size_t k) {
    if (w->bad || k > w->cap - w->at) { w->bad = true; return false; }
    return true;
}
static bool put_le(pf_wr_t *w, uint64_t v, int k) {
    if (!room(w, (size_t)k)) return false;
    for (int i = 0; i < k; i++) w->p[w->at++] = (uint8_t)(v >> (8 * i));
    return true;
}
bool pf_put_u8(pf_wr_t *w, uint8_t v)   { return put_le(w, v, 1); }
bool pf_put_u16(pf_wr_t *w, uint16_t v) { return put_le(w, v, 2); }
bool pf_put_u32(pf_wr_t *w, uint32_t v) { return put_le(w, v, 4); }
bool pf_put_u64(pf_wr_t *w, uint64_t v) { return put_le(w, v, 8); }

bool pf_put_str(pf_wr_t *w, const char *s) {
    size_t n = s ? strlen(s) : 0;
    if (n > 255) { w->bad = true; return false; }
    if (!room(w, 1 + n)) return false;
    w->p[w->at++] = (uint8_t)n;
    if (n) memcpy(w->p + w->at, s, n);
    w->at += n;
    return true;
}

bool pf_path_ok(const char *path, bool allow_root) {
    if (!path) return false;
    size_t n = strlen(path);
    if (n == 0) return allow_root;
    if (n > PF_PATH_MAX || path[0] == '/' || path[n - 1] == '/') return false;
    const char *seg = path;
    for (size_t i = 0; i <= n; i++) {
        unsigned char c = (unsigned char)path[i];
        if (c == '/' || c == 0) {
            if (&path[i] == seg || seg[0] == '.') return false;   /* empty, ".", "..", or a hidden name */
            seg = &path[i + 1];
        } else if (c < 0x20 || c == 0x7F || c == '\\') {
            return false;
        }
    }
    return true;
}

uint32_t pf_crc32(uint32_t crc, const void *data, size_t n) {
    const uint8_t *p = data;
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

void pf_join_init(pf_join_t *j) { j->have = 0; }

/* A write that is exactly one well-formed request (version, status 0, known flags, len = the rest of the write): the
 * app starts every frame on a write boundary, so a continuation of a waiting frame looks like this only by accident
 * of six header bytes at once. */
static bool whole_frame_at(const uint8_t *p, size_t n) {
    if (n < PF_HDR || p[0] != PROTO_VERSION || p[4] != 0 || (p[5] & ~PF_FLAG_MORE)) return false;
    size_t len = (size_t)(p[6] | p[7] << 8);
    return len <= PF_MAX_BODY && PF_HDR + len == n;
}

void pf_join_feed(pf_join_t *j, const uint8_t *p, size_t n, void (*fn)(void *ctx, const uint8_t *f, size_t n),
                  void *ctx) {
    if (j->have && whole_frame_at(p, n)) j->have = 0;          /* resync: the waiting half was stale */
    while (n) {
        size_t want = PF_HDR;
        if (j->have >= PF_HDR) want = PF_HDR + (size_t)(j->buf[6] | j->buf[7] << 8);
        size_t k = want - j->have < n ? want - j->have : n;
        memcpy(j->buf + j->have, p, k);
        j->have += k; p += k; n -= k;
        if (j->have < PF_HDR) return;
        size_t len = (size_t)(j->buf[6] | j->buf[7] << 8);
        if (len > PF_MAX_BODY) { fn(ctx, j->buf, PF_HDR); j->have = 0; return; }   /* the rest of this write too */
        if (j->have == PF_HDR + len) { fn(ctx, j->buf, j->have); j->have = 0; }
    }
}
