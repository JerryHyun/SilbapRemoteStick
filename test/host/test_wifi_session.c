/* The Wi-Fi session's handshake and frame tags (main/wifi_session.c), review-2 test 5: a replayed frame, a counter
 * gap, a wrong tag and a frame of the previous session are refused (and end the session); a handshake with a key the
 * stick does not hold opens nothing, so no command can follow. HMAC-SHA-256 here is a small SHA-256 written for this
 * test and checked against RFC 4231; the firmware uses mbedtls. */
#include <stdio.h>
#include <string.h>
#include "t.h"
#include "wifi_session.h"

/* ---- SHA-256 / HMAC (FIPS 180-4, RFC 2104) ---- */
typedef struct { uint32_t h[8]; uint64_t len; uint8_t b[64]; size_t n; } sha_t;
static const uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98,
    0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
    0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8,
    0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819,
    0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
    0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
    0xc67178f2 };
#define ROR(x, n) ((x) >> (n) | (x) << (32 - (n)))
static void blk(sha_t *s, const uint8_t *p) {
    uint32_t w[64], a[8];
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    memcpy(a, s->h, sizeof a);
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = a[7] + (ROR(a[4], 6) ^ ROR(a[4], 11) ^ ROR(a[4], 25)) + ((a[4] & a[5]) ^ (~a[4] & a[6])) + K[i] + w[i];
        uint32_t t2 = (ROR(a[0], 2) ^ ROR(a[0], 13) ^ ROR(a[0], 22)) + ((a[0] & a[1]) ^ (a[0] & a[2]) ^ (a[1] & a[2]));
        memmove(a + 1, a, 7 * sizeof a[0]);
        a[4] += t1; a[0] = t1 + t2;
    }
    for (int i = 0; i < 8; i++) s->h[i] += a[i];
}
static void sha_init(sha_t *s) {
    static const uint32_t H[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    memcpy(s->h, H, sizeof H); s->len = 0; s->n = 0;
}
static void sha_up(sha_t *s, const uint8_t *p, size_t n) {
    s->len += n;
    while (n) { s->b[s->n++] = *p++; n--; if (s->n == 64) { blk(s, s->b); s->n = 0; } }
}
static void sha_end(sha_t *s, uint8_t out[32]) {
    uint64_t bits = s->len * 8;
    uint8_t one = 0x80, z = 0;
    sha_up(s, &one, 1);
    while (s->n != 56) sha_up(s, &z, 1);
    for (int i = 7; i >= 0; i--) { uint8_t c = (uint8_t)(bits >> (8 * i)); sha_up(s, &c, 1); }
    for (int i = 0; i < 8; i++) { out[4 * i] = (uint8_t)(s->h[i] >> 24); out[4 * i + 1] = (uint8_t)(s->h[i] >> 16); out[4 * i + 2] = (uint8_t)(s->h[i] >> 8); out[4 * i + 3] = (uint8_t)s->h[i]; }
}
static void hmac_any(const uint8_t *key, size_t kn, const uint8_t *a, size_t an, const uint8_t *b, size_t bn,
                     const uint8_t *c, size_t cn, uint8_t out[32]) {
    uint8_t k[64] = { 0 }, pad[64], inner[32];
    if (kn > 64) { sha_t s; sha_init(&s); sha_up(&s, key, kn); sha_end(&s, k); } else memcpy(k, key, kn);
    sha_t s;
    for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x36;
    sha_init(&s); sha_up(&s, pad, 64); sha_up(&s, a, an); if (bn) sha_up(&s, b, bn); if (cn) sha_up(&s, c, cn); sha_end(&s, inner);
    for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x5c;
    sha_init(&s); sha_up(&s, pad, 64); sha_up(&s, inner, 32); sha_end(&s, out);
}
static void hmac(const uint8_t key[32], const uint8_t *a, size_t an, const uint8_t *b, size_t bn, const uint8_t *c,
                 size_t cn, uint8_t out[32]) { hmac_any(key, 32, a, an, b, bn, c, cn, out); }

static void test_hmac_vector(void) {
    uint8_t out[32];
    const char *d = "what do ya want for nothing?";
    hmac_any((const uint8_t *)"Jefe", 4, (const uint8_t *)d, strlen(d), NULL, 0, NULL, 0, out);
    static const uint8_t want[32] = { 0x5b, 0xdc, 0xc1, 0x46, 0xbf, 0x60, 0x75, 0x4e, 0x6a, 0x04, 0x24, 0x26, 0x08, 0x95,
                                      0x75, 0xc7, 0x5a, 0x00, 0x3f, 0x08, 0x9d, 0x27, 0x39, 0x83, 0x9d, 0xec, 0x58, 0xb9,
                                      0x64, 0xec, 0x38, 0x43 };   /* RFC 4231 test case 2 */
    T_CHECK(!memcmp(out, want, 32));
}

/* ---- the stick's bonds ---- */
static uint8_t KEYS[2][32];
static bool key_at(int i, uint8_t peer[7], uint8_t key[32]) {
    if (i < 0 || i >= 2) return false;
    memset(peer, 0, 7); peer[0] = 1; peer[6] = (uint8_t)(i + 10);
    memcpy(key, KEYS[i], 32);
    return true;
}

static void nonce(uint8_t n[WS_NONCE], uint8_t seed) { for (int i = 0; i < WS_NONCE; i++) n[i] = (uint8_t)(seed * 37 + i); }

/* Opens a session as the app holding key k; returns the session key the app derived. */
static bool open(ws_t *w, const uint8_t key[32], uint8_t seed, uint8_t session[32], uint8_t peer[7]) {
    uint8_t nc[WS_NONCE], ns[WS_NONCE], proof[32], want[32], reply[32];
    nonce(nc, seed); nonce(ns, (uint8_t)(seed + 100));
    ws_client(hmac, key, nc, ns, proof, want, session);
    bool ok = ws_accept(w, nc, ns, proof, key_at, 8, peer, reply);
    if (ok) T_CHECK(!memcmp(reply, want, 32));                   /* the app checks the stick holds the key too */
    return ok;
}
static bool send_frame(ws_t *w, const uint8_t session[32], uint64_t ctr, const uint8_t *f, size_t n) {
    uint8_t t[WS_TAG];
    ws_tag(hmac, session, 'A', ctr, f, n, t);
    return ws_rx(w, f, n, t);
}

static void test_session(void) {
    for (int i = 0; i < 32; i++) { KEYS[0][i] = (uint8_t)i; KEYS[1][i] = (uint8_t)(200 - i); }
    ws_t w; ws_init(&w, hmac);
    uint8_t s1[32], peer[7];
    const uint8_t f1[] = "frame one", f2[] = "frame two", f3[] = "frame three";
    T_CHECK(open(&w, KEYS[1], 1, s1, peer)); T_EQ_INT(peer[6], 11);
    T_CHECK(send_frame(&w, s1, 0, f1, sizeof f1));
    T_CHECK(send_frame(&w, s1, 1, f2, sizeof f2));
    /* the stick's own frames carry its counter, 'S' */
    uint8_t t[WS_TAG], e[WS_TAG];
    ws_tx(&w, f1, sizeof f1, t); ws_tag(hmac, s1, 'S', 0, f1, sizeof f1, e); T_CHECK(!memcmp(t, e, WS_TAG));
    ws_tx(&w, f2, sizeof f2, t); ws_tag(hmac, s1, 'S', 1, f2, sizeof f2, e); T_CHECK(!memcmp(t, e, WS_TAG));
    /* replay of frame 1 (counter 1 again): refused, and the session is over */
    T_CHECK(!send_frame(&w, s1, 1, f2, sizeof f2));
    T_CHECK(!w.open);
    T_CHECK(!send_frame(&w, s1, 2, f3, sizeof f3));             /* nothing passes once closed */

    /* a counter gap: frame 0, then frame 2 */
    T_CHECK(open(&w, KEYS[0], 2, s1, peer));
    T_CHECK(send_frame(&w, s1, 0, f1, sizeof f1));
    T_CHECK(!send_frame(&w, s1, 2, f3, sizeof f3)); T_CHECK(!w.open);

    /* a wrong tag (one bit flipped), and a changed frame under a right tag */
    T_CHECK(open(&w, KEYS[0], 3, s1, peer));
    ws_tag(hmac, s1, 'A', 0, f1, sizeof f1, t); t[5] ^= 1;
    T_CHECK(!ws_rx(&w, f1, sizeof f1, t)); T_CHECK(!w.open);
    T_CHECK(open(&w, KEYS[0], 4, s1, peer));
    ws_tag(hmac, s1, 'A', 0, f1, sizeof f1, t);
    T_CHECK(!ws_rx(&w, f2, sizeof f2, t));

    /* a frame of the previous session (same key, other nonces) in a new one */
    uint8_t old[32];
    T_CHECK(open(&w, KEYS[0], 5, old, peer));
    T_CHECK(send_frame(&w, old, 0, f1, sizeof f1));
    uint8_t s2[32];
    T_CHECK(open(&w, KEYS[0], 6, s2, peer));
    T_CHECK(memcmp(old, s2, 32) != 0);
    T_CHECK(!send_frame(&w, old, 0, f1, sizeof f1)); T_CHECK(!w.open);
    /* the stick's tag direction is not accepted as the app's (a reflected frame) */
    T_CHECK(open(&w, KEYS[0], 7, s2, peer));
    ws_tag(hmac, s2, 'S', 0, f1, sizeof f1, t);
    T_CHECK(!ws_rx(&w, f1, sizeof f1, t));
}

static void test_wrong_key(void) {
    ws_t w; ws_init(&w, hmac);
    uint8_t stranger[32], s[32], peer[7];
    memset(stranger, 0x5A, sizeof stranger);
    T_CHECK(!open(&w, stranger, 8, s, peer));
    T_CHECK(!w.open);
    uint8_t t[WS_TAG]; const uint8_t f[] = "HELLO";
    ws_tag(hmac, s, 'A', 0, f, sizeof f, t);
    T_CHECK(!ws_rx(&w, f, sizeof f, t));                        /* no command before a handshake that passed */
    uint8_t zero[32] = { 0 };
    ws_tag(hmac, zero, 'A', 0, f, sizeof f, t);
    T_CHECK(!ws_rx(&w, f, sizeof f, t));                        /* nor under an all-zero key */
}

int main(void) {
    T_RUN(test_hmac_vector);
    T_RUN(test_session);
    T_RUN(test_wrong_key);
    T_DONE();
}
