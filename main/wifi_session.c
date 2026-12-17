/* See wifi_session.h. */
#include "wifi_session.h"
#include <string.h>

static bool same(const uint8_t *a, const uint8_t *b, size_t n) {
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++) d |= a[i] ^ b[i];
    return d == 0;
}

void ws_init(ws_t *w, ws_hmac_fn hmac) { memset(w, 0, sizeof *w); w->hmac = hmac; }

void ws_tag(ws_hmac_fn hmac, const uint8_t session[32], uint8_t dir, uint64_t ctr, const uint8_t *f, size_t n,
            uint8_t out[WS_TAG]) {
    uint8_t hdr[9] = { dir };
    for (int i = 0; i < 8; i++) hdr[1 + i] = (uint8_t)(ctr >> (8 * i));
    uint8_t full[32];
    hmac(session, hdr, sizeof hdr, f, n, NULL, 0, full);
    memcpy(out, full, WS_TAG);
}

void ws_client(ws_hmac_fn hmac, const uint8_t key[32], const uint8_t nc[WS_NONCE], const uint8_t ns[WS_NONCE],
               uint8_t proof[32], uint8_t want_reply[32], uint8_t session[32]) {
    uint8_t t[6 + 2 * WS_NONCE];
    memcpy(t, "client", 6); memcpy(t + 6, nc, WS_NONCE); memcpy(t + 6 + WS_NONCE, ns, WS_NONCE);
    hmac(key, t, sizeof t, NULL, 0, NULL, 0, proof);
    hmac(key, (const uint8_t *)"stick", 5, ns, WS_NONCE, nc, WS_NONCE, want_reply);
    hmac(key, (const uint8_t *)"session", 7, nc, WS_NONCE, ns, WS_NONCE, session);
}

bool ws_accept(ws_t *w, const uint8_t nc[WS_NONCE], const uint8_t ns[WS_NONCE], const uint8_t proof[32],
               ws_key_at_fn key_at, int max_keys, uint8_t peer[7], uint8_t reply[32]) {
    ws_close(w);
    uint8_t key[32], want[32];
    bool found = false;
    for (int i = 0; i < max_keys && !found; i++) {
        if (!key_at(i, peer, key)) continue;
        w->hmac(key, (const uint8_t *)"client", 6, nc, WS_NONCE, ns, WS_NONCE, want);
        found = same(want, proof, 32);
    }
    if (found) {
        w->hmac(key, (const uint8_t *)"stick", 5, ns, WS_NONCE, nc, WS_NONCE, reply);
        w->hmac(key, (const uint8_t *)"session", 7, nc, WS_NONCE, ns, WS_NONCE, w->session);
        w->tx = w->rx = 0;
        w->open = true;
    }
    memset(key, 0, sizeof key);
    return found;
}

bool ws_rx(ws_t *w, const uint8_t *frame, size_t n, const uint8_t tag[WS_TAG]) {
    if (!w->open) return false;
    uint8_t t[WS_TAG];
    ws_tag(w->hmac, w->session, 'A', w->rx, frame, n, t);
    if (!same(t, tag, WS_TAG)) { ws_close(w); return false; }
    w->rx++;
    return true;
}

void ws_tx(ws_t *w, const uint8_t *frame, size_t n, uint8_t tag[WS_TAG]) {
    ws_tag(w->hmac, w->session, 'S', w->tx++, frame, n, tag);
}

void ws_close(ws_t *w) {
    ws_hmac_fn h = w->hmac;
    memset(w, 0, sizeof *w);
    w->hmac = h;
}
