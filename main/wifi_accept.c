#include "wifi_accept.h"

void wa_init(wa_t *w) {
    w->n = 0;
    w->has_pend = false;
    w->pend_start = 0;
    w->pend.fd = -1;
}

int wa_arrive(wa_t *w, int fd, uint32_t addr, uint32_t now, int closed[WA_SLOTS + 1]) {
    (void)now;
    int c = 0;
    if (w->has_pend && w->pend.addr == addr) {      /* same peer again: its pending turn carries over */
        closed[c++] = w->pend.fd;
        w->pend.fd = fd;
        return c;
    }
    for (int i = 0; i < w->n; i++)
        if (w->q[i].addr == addr) {                 /* same peer again: replaces its entry, keeps its place */
            closed[c++] = w->q[i].fd;
            w->q[i].fd = fd;
            return c;
        }
    if (w->n + (w->has_pend ? 1 : 0) >= WA_SLOTS) { closed[c++] = fd; return c; }
    w->q[w->n].fd = fd;
    w->q[w->n].addr = addr;
    w->q[w->n].at = now;
    w->n++;
    return c;
}

int wa_current(const wa_t *w) { return w->has_pend ? w->pend.fd : -1; }

int wa_promote(wa_t *w, uint32_t now, int closed[WA_SLOTS + 1]) {
    int c = 0;
    if (w->has_pend) return 0;
    while (w->n > 0) {
        wa_ent_t e = w->q[0];
        for (int i = 1; i < w->n; i++) w->q[i - 1] = w->q[i];
        w->n--;
        if ((uint32_t)(now - e.at) > WA_WAIT_MAX_MS) { closed[c++] = e.fd; continue; }
        w->pend = e;
        w->has_pend = true;
        w->pend_start = now;
        break;
    }
    return c;
}

bool wa_timed_out(const wa_t *w, uint32_t now) {
    return w->has_pend && (uint32_t)(now - w->pend_start) >= WA_HANDSHAKE_MS;
}

bool wa_preempt(const wa_t *w, uint32_t now) {
    return w->has_pend && w->n > 0 && (uint32_t)(now - w->pend_start) >= WA_GRACE_MS;
}

uint32_t wa_wake_ms(const wa_t *w, uint32_t now) {
    if (!w->has_pend) return WA_NEVER;
    uint32_t age = now - w->pend_start;
    uint32_t t = age >= WA_HANDSHAKE_MS ? 0 : WA_HANDSHAKE_MS - age;
    if (w->n > 0) {
        uint32_t g = age >= WA_GRACE_MS ? 0 : WA_GRACE_MS - age;
        if (g < t) t = g;
    }
    return t;
}

int wa_finish(wa_t *w) {
    int fd = w->has_pend ? w->pend.fd : -1;
    w->has_pend = false;
    w->pend.fd = -1;
    return fd;
}

int wa_drop_waiting(wa_t *w, int closed[WA_SLOTS + 1]) {
    int c = 0;
    for (int i = 0; i < w->n; i++) closed[c++] = w->q[i].fd;
    w->n = 0;
    return c;
}
