#pragma once
/* Who gets the Wi-Fi handshake slot, without sockets or ESP-IDF (review finding I3). wifi_link.c moves the bytes;
 * this decides. Host-tested by test/host/test_wifi_accept.c.
 *
 * One handshake runs at a time (the "pending" connection). Everyone else waits in a short FIFO.
 *  - The whole handshake has one deadline (WA_HANDSHAKE_MS), not one per read: a peer that sends a byte every 9 s
 *    is cut at the deadline.
 *  - A pending connection that has held the slot for WA_GRACE_MS is displaced as soon as another connection waits.
 *    An authenticated session is never in this table: wa_finish() hands it to the caller, and nothing here can
 *    displace it.
 *  - One peer address holds one entry: a reconnect from the same address replaces its own earlier entry (a waiting
 *    one keeps its place in line, the pending one keeps its start time), so a stranger that reconnects in a loop
 *    gains no turns and cannot push anyone back.
 *  - The table has WA_SLOTS entries including the pending one; a newcomer that finds it full is refused.
 * Worst case before the owner's handshake starts, with k other addresses ahead of it: k * WA_GRACE_MS
 * (one stranger address: 1 s). Times are milliseconds on any monotonic u32 clock. */
#include <stdbool.h>
#include <stdint.h>

#define WA_SLOTS        4
#define WA_HANDSHAKE_MS 2500u   /* total, for the whole handshake */
#define WA_GRACE_MS     1000u   /* a pending handshake older than this yields to a waiting connection */
#define WA_WAIT_MAX_MS  5000u   /* a connection that waited this long is dropped, not served */
#define WA_NEVER        0xFFFFFFFFu

typedef struct { int fd; uint32_t addr; uint32_t at; } wa_ent_t;
typedef struct {
    wa_ent_t q[WA_SLOTS];    /* waiting, oldest first */
    int n;
    wa_ent_t pend;           /* the handshake in progress */
    bool has_pend;
    uint32_t pend_start;
} wa_t;

void wa_init(wa_t *w);
/* A new connection from `addr`. Writes the fds the caller must close to closed[] (room for WA_SLOTS + 1) and
 * returns how many; the newcomer itself is among them when refused. */
int wa_arrive(wa_t *w, int fd, uint32_t addr, uint32_t now, int closed[WA_SLOTS + 1]);
/* The pending handshake's fd, or -1. It changes when the same address reconnects. */
int wa_current(const wa_t *w);
/* No handshake pending: drops waiters older than WA_WAIT_MAX_MS (fds into closed[]), starts the oldest left.
 * Returns the number of fds to close; wa_current() is then the fd to handshake, or -1. */
int wa_promote(wa_t *w, uint32_t now, int closed[WA_SLOTS + 1]);
bool wa_timed_out(const wa_t *w, uint32_t now);   /* the handshake deadline passed */
bool wa_preempt(const wa_t *w, uint32_t now);     /* held the slot past the grace and someone waits */
uint32_t wa_wake_ms(const wa_t *w, uint32_t now); /* ms until the pending one times out or yields, WA_NEVER if none */
/* The handshake ended (any way): the slot is free. Returns the fd, which the caller closes or keeps. */
int wa_finish(wa_t *w);
/* An authenticated session starts: refuse the waiters now (they retry). Returns the number to close. */
int wa_drop_waiting(wa_t *w, int closed[WA_SLOTS + 1]);
