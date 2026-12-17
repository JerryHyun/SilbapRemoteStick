#include <string.h>
#include "t.h"
#include "proto_frame.h"

static void test_roundtrip(void) {
    uint8_t b[PF_HDR + 32];
    pf_wr_t w; pf_wr_init(&w, b + PF_HDR, 32);
    T_CHECK(pf_put_u8(&w, 7)); T_CHECK(pf_put_u16(&w, 0xBEEF)); T_CHECK(pf_put_u32(&w, 0x01020304));
    T_CHECK(pf_put_u64(&w, 0x1122334455667788ull)); T_CHECK(pf_put_str(&w, "EMB/Embf"));
    size_t n = pf_encode_hdr(b, sizeof b, 0x20 | PF_OP_RESPONSE, 0x1234, PR_OK, 0, (uint16_t)w.at);
    T_EQ_INT(n, PF_HDR + w.at);
    T_EQ_INT(b[2], 0x34); T_EQ_INT(b[3], 0x12);                       /* little-endian seq */
    pf_frame_t f; size_t used = 0;
    T_EQ_INT(pf_decode(b, n + 5, &f, &used), PR_OK);                  /* trailing bytes of a stream are left */
    T_EQ_INT(used, n); T_EQ_INT(f.op, 0xA0); T_EQ_INT(f.seq, 0x1234); T_EQ_INT(f.len, w.at);
    pf_rd_t r; pf_rd_init(&r, f.body, f.len);
    uint8_t a; uint16_t c; uint32_t d; uint64_t e; char s[16];
    T_CHECK(pf_get_u8(&r, &a) && a == 7); T_CHECK(pf_get_u16(&r, &c) && c == 0xBEEF);
    T_CHECK(pf_get_u32(&r, &d) && d == 0x01020304); T_CHECK(pf_get_u64(&r, &e) && e == 0x1122334455667788ull);
    T_CHECK(pf_get_str(&r, s, sizeof s)); T_EQ_STR(s, "EMB/Embf");
    T_CHECK(pf_rd_done(&r));
}

static void test_decode_rejects(void) {
    uint8_t b[PF_HDR + 4] = { PROTO_VERSION, 1, 1, 0, 0, 0, 4, 0, 1, 2, 3, 4 };
    pf_frame_t f; size_t used;
    T_EQ_INT(pf_decode(b, PF_HDR - 1, &f, &used), PR_BAD_FRAME);      /* short header */
    T_EQ_INT(pf_decode(b, PF_HDR + 3, &f, &used), PR_BAD_FRAME);      /* body cut short */
    T_EQ_INT(pf_decode(b, sizeof b, &f, &used), PR_OK);
    b[5] = 0x02; T_EQ_INT(pf_decode(b, sizeof b, &f, &used), PR_OK);   /* unknown flag bits are ignored */
    b[5] = PF_FLAG_MORE; T_EQ_INT(pf_decode(b, sizeof b, &f, &used), PR_OK);
    b[0] = PROTO_VERSION + 1; T_EQ_INT(pf_decode(b, sizeof b, &f, &used), PR_VERSION); T_EQ_INT(f.seq, 1);   /* seq still known */
    uint8_t big[PF_HDR] = { PROTO_VERSION, 1, 0, 0, 0, 0, (PF_MAX_BODY + 1) & 0xFF, (PF_MAX_BODY + 1) >> 8 };
    T_EQ_INT(pf_decode(big, sizeof big, &f, &used), PR_BAD_FRAME);
    uint8_t out[PF_HDR + PF_MAX_BODY + 1];
    T_EQ_INT(pf_encode_hdr(out, sizeof out, 1, 1, 0, 0, PF_MAX_BODY + 1), 0);
    T_EQ_INT(pf_encode_hdr(out, PF_HDR + 3, 1, 1, 0, 0, 4), 0);
}

static void test_reader_bounds(void) {
    uint8_t b[] = { 5, 'a', 'b' };                                     /* string claims 5 bytes, has 2 */
    pf_rd_t r; char s[8]; uint32_t v;
    pf_rd_init(&r, b, sizeof b);
    T_CHECK(!pf_get_str(&r, s, sizeof s)); T_CHECK(r.bad);
    uint8_t one; T_CHECK(!pf_get_u8(&r, &one));                         /* sticky */
    uint8_t c[] = { 3, 'a', 0, 'b' };                                  /* embedded NUL */
    pf_rd_init(&r, c, sizeof c); T_CHECK(!pf_get_str(&r, s, sizeof s));
    uint8_t d[] = { 3, 'a', 'b', 'c' };
    pf_rd_init(&r, d, sizeof d); T_CHECK(!pf_get_str(&r, s, 3));       /* no room for the NUL */
    pf_rd_init(&r, d, 3); T_CHECK(!pf_get_u32(&r, &v));
    pf_rd_init(&r, d, sizeof d); T_CHECK(pf_get_u8(&r, &one)); T_CHECK(!pf_rd_done(&r));   /* bytes left over */
    uint8_t o[4]; pf_wr_t w; pf_wr_init(&w, o, sizeof o);
    T_CHECK(pf_put_u32(&w, 1)); T_CHECK(!pf_put_u8(&w, 1)); T_CHECK(w.bad);
    pf_wr_init(&w, o, sizeof o); T_CHECK(!pf_put_str(&w, "abcd"));      /* 1 + 4 > 4 */
    char longs[300]; memset(longs, 'x', 299); longs[299] = 0;
    uint8_t big[400]; pf_wr_init(&w, big, sizeof big); T_CHECK(!pf_put_str(&w, longs));
}

static void test_paths(void) {
    T_CHECK(pf_path_ok("a.jef", false));
    T_CHECK(pf_path_ok("EMB/Embf/x.jef", false));
    T_CHECK(pf_path_ok("", true));
    T_CHECK(!pf_path_ok("", false));
    T_CHECK(!pf_path_ok("/a", false)); T_CHECK(!pf_path_ok("a/", false)); T_CHECK(!pf_path_ok("a//b", false));
    T_CHECK(!pf_path_ok("..", false)); T_CHECK(!pf_path_ok("a/../b", false)); T_CHECK(!pf_path_ok("./a", false));
    T_CHECK(!pf_path_ok(".silbap/tmp", false)); T_CHECK(!pf_path_ok(".hooploop/tmp", false)); T_CHECK(!pf_path_ok("a/.hidden", false));
    T_CHECK(!pf_path_ok("a\\b", false)); T_CHECK(!pf_path_ok("a\tb", false));
    char p[66]; memset(p, 'a', 64); p[64] = 0; T_CHECK(pf_path_ok(p, false));
    p[64] = 'a'; p[65] = 0; T_CHECK(!pf_path_ok(p, false));
    T_CHECK(pf_path_ok("자수/꽃.jef", false));                          /* UTF-8 is fine */
    T_CHECK(!pf_path_ok(NULL, true));
}

/* review-2 Minor: BLE command writes are joined into frames by the header's len. Bytes after a frame in the same write
 * start the next frame (they used to be dropped), a header with an impossible len is answered BAD_FRAME and dropped,
 * and a write that starts with a whole valid frame while a partial one waits throws the partial away (resync) instead
 * of gluing a stale half to it until the link ends. */
static int got_n, got_len[8]; static uint8_t got_op[8];
static void on_frame(void *ctx, const uint8_t *f, size_t n) {
    (void)ctx;
    if (got_n < 8) { got_op[got_n] = f[1]; got_len[got_n] = (int)n; }
    got_n++;
}
static size_t mk(uint8_t *b, uint8_t op, uint16_t len) {
    size_t n = pf_encode_hdr(b, PF_HDR + len, op, 1, 0, 0, len);
    memset(b + PF_HDR, 'x', len);
    return n;
}
static void test_join(void) {
    static pf_join_t j; pf_join_init(&j);
    uint8_t a[PF_HDR + 40], b[PF_HDR + 3], w[200];
    size_t na = mk(a, 0x10, 40), nb = mk(b, 0x11, 3);
    got_n = 0;
    pf_join_feed(&j, a, 20, on_frame, NULL); T_EQ_INT(got_n, 0);       /* half a frame */
    memcpy(w, a + 20, na - 20); memcpy(w + na - 20, b, nb);           /* its rest and a whole second one */
    pf_join_feed(&j, w, na - 20 + nb, on_frame, NULL);
    T_EQ_INT(got_n, 2); T_EQ_INT(got_op[0], 0x10); T_EQ_INT(got_len[0], (int)na); T_EQ_INT(got_op[1], 0x11);
    got_n = 0;
    pf_join_feed(&j, a, 12, on_frame, NULL);                           /* a stale half ... */
    pf_join_feed(&j, b, nb, on_frame, NULL);                           /* ... then a fresh whole frame */
    T_EQ_INT(got_n, 1); T_EQ_INT(got_op[0], 0x11); T_EQ_INT(got_len[0], (int)nb);
    got_n = 0;
    pf_join_feed(&j, a, 12, on_frame, NULL);                           /* a stale half, then a whole frame whose */
    uint8_t fl[PF_HDR + 3]; memcpy(fl, b, nb); fl[5] = 0xF0;           /* flag bits are unknown: still a fresh frame */
    pf_join_feed(&j, fl, nb, on_frame, NULL);
    T_EQ_INT(got_n, 1); T_EQ_INT(got_op[0], 0x11); T_EQ_INT(got_len[0], (int)nb);
    got_n = 0;
    uint8_t bad[PF_HDR]; pf_encode_hdr(bad, sizeof bad, 0x12, 1, 0, 0, 0); bad[6] = 0xFF; bad[7] = 0xFF;
    pf_join_feed(&j, bad, sizeof bad, on_frame, NULL);
    T_EQ_INT(got_n, 1); T_EQ_INT(got_len[0], PF_HDR);                 /* header only: the caller answers BAD_FRAME */
    pf_join_feed(&j, b, nb, on_frame, NULL); T_EQ_INT(got_n, 2);       /* and the next frame is clean */
}

static void test_crc32(void) {
    T_EQ_INT(pf_crc32(0, "123456789", 9), 0xCBF43926u);                /* the standard check value */
    T_EQ_INT(pf_crc32(0, "", 0), 0);
    uint32_t c = pf_crc32(0, "1234", 4); c = pf_crc32(c, "56789", 5);
    T_EQ_INT(c, 0xCBF43926u);                                          /* chains */
}

int main(void) {
    T_RUN(test_roundtrip); T_RUN(test_decode_rejects); T_RUN(test_reader_bounds); T_RUN(test_paths);
    T_RUN(test_crc32); T_RUN(test_join);
    T_DONE();
}
