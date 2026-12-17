#pragma once
/* The Wi-Fi session's security, without sockets (protocol.md 3.2): the key handshake and the per-frame tags.
 * wifi_link.c moves the bytes; this decides. Host-tested by test/host/test_wifi_session.c (review-2 test 5).
 *
 * Handshake: the app sends "HLW1" + nonce nc, the stick answers "HLW1" + nonce ns, the app proves a key with
 * HMAC(key, "client" || nc || ns); the stick finds the bond whose app key gives that proof, answers
 * HMAC(key, "stick" || ns || nc), and both derive S = HMAC(key, "session" || nc || ns).
 * Frames: tag = HMAC(S, dir || counter LE u64 || frame)[0..16], counters from 0 per direction per session. A frame
 * whose tag does not match the next expected counter (a replay, a gap, a frame of an earlier session, a forged one)
 * ends the session. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WS_NONCE 16
#define WS_TAG   16

typedef void (*ws_hmac_fn)(const uint8_t key[32], const uint8_t *a, size_t an, const uint8_t *b, size_t bn,
                           const uint8_t *c, size_t cn, uint8_t out[32]);
/* Walks the bonds that have an app key: false past the end (applink_app_key_at). */
typedef bool (*ws_key_at_fn)(int i, uint8_t peer[7], uint8_t key[32]);

typedef struct {
    ws_hmac_fn hmac;
    uint8_t session[32];
    uint64_t tx, rx;
    bool open;
} ws_t;

void ws_init(ws_t *w, ws_hmac_fn hmac);
/* The stick's side of the proof. True: a bond's key gave `proof`; *peer is that bond, reply[] is the stick's answer
 * and the session is open with both counters at 0. False: nothing is open (close the connection). */
bool ws_accept(ws_t *w, const uint8_t nc[WS_NONCE], const uint8_t ns[WS_NONCE], const uint8_t proof[32],
               ws_key_at_fn key_at, int max_keys, uint8_t peer[7], uint8_t reply[32]);
/* A received frame and its tag: true when it is the next frame of this session (the counter advances); false ends
 * the session (ws_close). */
bool ws_rx(ws_t *w, const uint8_t *frame, size_t n, const uint8_t tag[WS_TAG]);
/* The tag for the next frame the stick sends (the counter advances). */
void ws_tx(ws_t *w, const uint8_t *frame, size_t n, uint8_t tag[WS_TAG]);
void ws_close(ws_t *w);                                  /* wipes the session key */
/* The app's side, for tests and tools: its proof, the stick's expected answer, and the session key. */
void ws_client(ws_hmac_fn hmac, const uint8_t key[32], const uint8_t nc[WS_NONCE], const uint8_t ns[WS_NONCE],
               uint8_t proof[32], uint8_t want_reply[32], uint8_t session[32]);
/* The tag of a frame under a session key, for direction 'A' (app to stick) or 'S'. */
void ws_tag(ws_hmac_fn hmac, const uint8_t session[32], uint8_t dir, uint64_t ctr, const uint8_t *f, size_t n,
            uint8_t out[WS_TAG]);
