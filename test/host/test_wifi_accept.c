/* Who gets the Wi-Fi handshake slot (main/wifi_accept.c), review finding I3. A 1 ms tick simulation of the accept
 * loop in wifi_link.c: strangers never finish a handshake; the owner would. The old policy (one client at a time,
 * 10 s per read, no total deadline) is modelled by old_slot_ms() to show that these tests tell the two apart. */
#include <stdio.h>
#include "t.h"
#include "wifi_accept.h"

#define STRANGER 0x0A000063u
#define OWNER    0x0A000002u

/* Old policy: the slot is held until the handshake's 52 bytes (4+16 hello, 32 proof) arrived, and each recv
 * waits up to 10 s, so a peer sending one byte every 9 s holds it for 52 * 9 s. */
static uint32_t old_slot_ms(void) { return 52u * 9000u; }

typedef struct { wa_t w; int next_fd; uint32_t closed_at[64]; int n_closed; uint32_t now; } sim_t;
static void sim_close(sim_t *s, int fd) { (void)fd; s->n_closed++; }
static int sim_arrive(sim_t *s, uint32_t addr) {
    int cl[WA_SLOTS + 1], fd = s->next_fd++;
    int n = wa_arrive(&s->w, fd, addr, s->now, cl);
    for (int i = 0; i < n; i++) sim_close(s, cl[i]);
    return fd;
}
/* One tick of the loop: promote when idle, then cut a pending handshake that timed out or has to yield. Returns the
 * address whose handshake is running now (0 if none). `addr_of` maps fd to address through the fd numbering. */
static uint32_t g_addr[4096];
static uint32_t sim_tick(sim_t *s) {
    int cl[WA_SLOTS + 1];
    bool cut = false;
    int cur = wa_current(&s->w);
    if (cur >= 0 && (wa_timed_out(&s->w, s->now) || wa_preempt(&s->w, s->now))) {
        sim_close(s, wa_finish(&s->w));
        cut = true;
    }
    if (wa_current(&s->w) < 0) {
        int n = wa_promote(&s->w, s->now, cl);   /* the loop promotes right after a cut */
        for (int i = 0; i < n; i++) sim_close(s, cl[i]);
    }
    cur = wa_current(&s->w);
    if (cut && cur < 0) return 0;
    return cur >= 0 ? g_addr[cur & 4095] : 0;
}
static int arrive_as(sim_t *s, uint32_t addr) {
    g_addr[s->next_fd & 4095] = addr;
    return sim_arrive(s, addr);
}

/* (a) a peer sending one byte every 9 s is cut at the handshake deadline, not after minutes. */
static void test_slow_loris_cut_at_deadline(void) {
    sim_t s = { .next_fd = 1 };
    wa_init(&s.w);
    arrive_as(&s, STRANGER);
    uint32_t cut = 0;
    for (s.now = 0; s.now < 20000; s.now++) {
        if (!sim_tick(&s)) { cut = s.now; break; }
    }
    /* the handshake starts at tick 0 and is cut when the total deadline passes */
    T_CHECK(cut == WA_HANDSHAKE_MS);
    T_CHECK(old_slot_ms() > 100u * WA_HANDSHAKE_MS);       /* the old policy: about 7.8 minutes */
    T_EQ_INT(wa_wake_ms(&s.w, 0), WA_NEVER);               /* nothing pending after the cut */
}

/* (b) a stranger reconnecting every `period` ms never keeps the owner out for more than WA_GRACE_MS. */
static uint32_t owner_delay(uint32_t owner_at, uint32_t period) {
    sim_t s = { .next_fd = 1 };
    wa_init(&s.w);
    for (s.now = 0; s.now < owner_at + 6000; s.now++) {
        if (s.now % period == 0) arrive_as(&s, STRANGER);
        if (s.now == owner_at) arrive_as(&s, OWNER);
        if (sim_tick(&s) == OWNER) return s.now >= owner_at ? s.now - owner_at : 0;
    }
    return 0xFFFFFFFFu;
}
static void test_stranger_loop_cannot_lock_owner_out(void) {
    uint32_t worst = 0;
    static const uint32_t periods[] = { 1, 7, 50, 333, 999, 1000, 2400 };
    for (unsigned p = 0; p < sizeof periods / sizeof *periods; p++)
        for (uint32_t at = 0; at < 6000; at += 13) {
            uint32_t d = owner_delay(at, periods[p]);
            if (d > worst) worst = d;
        }
    printf("  worst owner delay before its handshake starts: %u ms (old policy: %u ms)\n", (unsigned)worst, (unsigned)old_slot_ms());
    T_CHECK(worst <= WA_GRACE_MS);
    T_CHECK(worst + 1 > WA_GRACE_MS - 20);                  /* the bound is tight, not accidentally lax */
    T_CHECK(old_slot_ms() > 400u * WA_GRACE_MS);
}

/* k different stranger addresses ahead of the owner: k * grace; a full table refuses the newcomer. */
static void test_several_strangers_and_full_table(void) {
    sim_t s = { .next_fd = 1 };
    wa_init(&s.w);
    for (uint32_t a = 0; a < 3; a++) arrive_as(&s, STRANGER + a);
    arrive_as(&s, OWNER);
    int closed_before = s.n_closed;
    arrive_as(&s, STRANGER + 9);                           /* 5th address: table is full */
    T_EQ_INT(s.n_closed, closed_before + 1);
    uint32_t start = 0;
    for (s.now = 0; s.now < 6000; s.now++)
        if (sim_tick(&s) == OWNER) { start = s.now; break; }
    T_CHECK(start > 0 && start <= 3 * WA_GRACE_MS);
    T_CHECK(start >= 3 * WA_GRACE_MS - 5);
}

/* The same address reconnecting does not gain turns: its pending turn keeps the start time. */
static void test_same_address_keeps_turn_time(void) {
    sim_t s = { .next_fd = 1 };
    wa_init(&s.w);
    arrive_as(&s, STRANGER);
    s.now = 0; sim_tick(&s);
    s.now = 900; arrive_as(&s, STRANGER);                  /* replaces the pending fd, start stays 0 */
    arrive_as(&s, OWNER);
    s.now = 999; T_CHECK(!wa_preempt(&s.w, s.now));
    s.now = 1000; T_CHECK(wa_preempt(&s.w, s.now));
    T_EQ_INT(wa_wake_ms(&s.w, 990), 10);
}

/* Waiters that waited too long are dropped at promotion; waiters are refused when a session starts. */
static void test_expiry_and_session_start(void) {
    sim_t s = { .next_fd = 1 };
    wa_init(&s.w);
    arrive_as(&s, STRANGER);
    s.now = WA_WAIT_MAX_MS + 1;
    int cl[WA_SLOTS + 1];
    T_EQ_INT(wa_promote(&s.w, s.now, cl), 1);
    T_EQ_INT(wa_current(&s.w), -1);
    arrive_as(&s, STRANGER); arrive_as(&s, OWNER);
    wa_promote(&s.w, s.now, cl);
    int fd = wa_finish(&s.w);                              /* it authenticated: the caller keeps fd */
    T_CHECK(fd > 0);
    T_EQ_INT(wa_drop_waiting(&s.w, cl), 1);                /* the other waiter is refused during the session */
    T_EQ_INT(wa_current(&s.w), -1);
}

int main(void) {
    T_RUN(test_slow_loris_cut_at_deadline);
    T_RUN(test_stranger_loop_cannot_lock_owner_out);
    T_RUN(test_several_strangers_and_full_table);
    T_RUN(test_same_address_keeps_turn_time);
    T_RUN(test_expiry_and_session_start);
    T_DONE();
}
