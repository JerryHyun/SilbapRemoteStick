#include "pairing.h"
#include <string.h>

static uint32_t since(uint32_t now, uint32_t t) { return now - t; }   /* wrap-safe */
static void go(pw_t *p, pw_state_t st, uint32_t now) { p->st = st; p->since = now; }

void pw_init(pw_t *p) { memset(p, 0, sizeof *p); p->st = PW_CLOSED; }

void pw_open(pw_t *p, uint32_t now) {
    if (p->st == PW_LOCKED) return;                  /* the lock is not shortened by asking again */
    if (p->st == PW_CLOSED) p->wrong = 0;
    p->window_start = now;
    if (p->st != PW_PASSKEY) go(p, PW_OPEN, now);
}

void pw_close(pw_t *p, uint32_t now) {
    if (p->st == PW_LOCKED) return;
    go(p, PW_CLOSED, now);
    p->wrong = 0;
}

bool pw_passkey_start(pw_t *p, uint32_t now, uint32_t rnd) {
    if (p->st != PW_OPEN) return false;
    p->passkey = rnd % 1000000u;
    go(p, PW_PASSKEY, now);
    return true;
}

void pw_passkey_result(pw_t *p, uint32_t now, bool ok, bool wrong) {
    if (p->st != PW_PASSKEY) return;
    p->passkey = 0;
    if (ok) { go(p, PW_CLOSED, now); p->wrong = 0; return; }
    if (wrong && ++p->wrong >= PAIR_MAX_WRONG) { go(p, PW_LOCKED, now); return; }
    go(p, PW_OPEN, now);
}

bool pw_tick(pw_t *p, uint32_t now) {
    switch (p->st) {
    case PW_OPEN:
        if (since(now, p->window_start) >= PAIR_WINDOW_MS) { go(p, PW_CLOSED, now); p->wrong = 0; return true; }
        return false;
    case PW_PASSKEY:
        if (since(now, p->since) >= PAIR_PASSKEY_MS) { p->passkey = 0; go(p, PW_OPEN, now); return true; }
        return false;
    case PW_LOCKED:
        if (since(now, p->since) >= PAIR_LOCK_MS) { go(p, PW_CLOSED, now); p->wrong = 0; return true; }
        return false;
    default:
        return false;
    }
}

bool pw_is_open(const pw_t *p) { return p->st == PW_OPEN || p->st == PW_PASSKEY; }

uint32_t pw_seconds_left(const pw_t *p, uint32_t now) {
    uint32_t total, from;
    switch (p->st) {
    case PW_OPEN: case PW_PASSKEY: total = PAIR_WINDOW_MS; from = p->window_start; break;
    case PW_LOCKED: total = PAIR_LOCK_MS; from = p->since; break;
    default: return 0;
    }
    uint32_t e = since(now, from);
    return e >= total ? 0 : (total - e + 999u) / 1000u;
}

void bt_init(bond_table_t *t) { memset(t, 0, sizeof *t); }

int bt_find(const bond_table_t *t, const uint8_t addr[7]) {
    for (int i = 0; i < PAIR_MAX_BONDS; i++)
        if (t->b[i].used && !memcmp(t->b[i].addr, addr, 7)) return i;
    return -1;
}

int bt_touch(bond_table_t *t, const uint8_t addr[7]) {
    int i = bt_find(t, addr);
    if (i >= 0) t->b[i].last_used = ++t->counter;
    return i;
}

int bt_add(bond_table_t *t, const uint8_t addr[7], const char *platform, bond_t *evicted, bool *did_evict) {
    if (did_evict) *did_evict = false;
    int i = bt_find(t, addr);
    if (i < 0) {
        for (int k = 0; k < PAIR_MAX_BONDS && i < 0; k++) if (!t->b[k].used) i = k;
    }
    if (i < 0) {                                      /* full: evict the least recently used */
        i = 0;
        for (int k = 1; k < PAIR_MAX_BONDS; k++) if (t->b[k].last_used < t->b[i].last_used) i = k;
        if (evicted) *evicted = t->b[i];
        if (did_evict) *did_evict = true;
    }
    memset(&t->b[i], 0, sizeof t->b[i]);
    t->b[i].used = true;
    memcpy(t->b[i].addr, addr, 7);
    if (platform) { strncpy(t->b[i].platform, platform, PAIR_PLATFORM_MAX); t->b[i].platform[PAIR_PLATFORM_MAX] = 0; }
    t->b[i].last_used = ++t->counter;
    return i;
}

bool bt_remove(bond_table_t *t, const uint8_t addr[7]) {
    int i = bt_find(t, addr);
    if (i < 0) return false;
    memset(&t->b[i], 0, sizeof t->b[i]);
    return true;
}

void bt_clear(bond_table_t *t) { uint32_t c = t->counter; bt_init(t); t->counter = c; }

int bt_count(const bond_table_t *t) {
    int n = 0;
    for (int i = 0; i < PAIR_MAX_BONDS; i++) n += t->b[i].used;
    return n;
}
