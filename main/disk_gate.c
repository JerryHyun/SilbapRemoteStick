/* Pure disk-ownership rules. See disk_gate.h. */
#include "disk_gate.h"
#include <stddef.h>

void dg_host_attach(dg_host_t *h) {
    if (!h) return;
    h->released = false;
    h->prevent = false;
}

void dg_host_write(dg_host_t *h) {
    if (h) h->released = false;
}

void dg_host_start_stop(dg_host_t *h, bool start, bool load_eject) {
    if (!h) return;
    if (load_eject && !start) h->released = true;      /* eject */
    else if (start) h->released = false;               /* load / start again: the host takes it back */
}

void dg_host_prevent_allow(dg_host_t *h, bool prevent) {
    if (!h) return;
    if (prevent) {
        h->prevent = true;
        h->released = false;
    } else {
        /* ALLOW alone is noise (some hosts send it at mount); ALLOW after PREVENT is the host letting go. */
        if (h->prevent) h->released = true;
        h->prevent = false;
    }
}

static bool host_wrote_recently(const dg_input_t *in, uint32_t now) {
    return in->last_host_write && (uint32_t)(now - in->last_host_write) < DG_QUIET_MS;
}

static bool host_reading(const dg_input_t *in, uint32_t now) {
    return in->last_host_read && (uint32_t)(now - in->last_host_read) < DG_READ_QUIET_MS &&
           (uint32_t)(now - in->read_burst_start) < DG_READ_CAP_MS;
}

void dg_host_read(dg_reads_t *r, uint32_t now) {
    if (!r) return;
    if (!r->last || (uint32_t)(now - r->last) >= DG_READ_QUIET_MS) r->burst_start = now;
    r->last = now ? now : 1;
}

dg_result_t dg_decide(const dg_input_t *in, uint32_t now) {
    if (!in || !in->disk_ok) return DG_NO_DISK;
    if (in->stick_busy) return DG_BUSY_STICK;
    if (in->host_released) return DG_GO;
    if (host_wrote_recently(in, now)) return DG_BUSY_HOST;
    if (host_reading(in, now)) return DG_BUSY_HOST;
    return DG_GO;
}

uint32_t dg_wait_ms(const dg_input_t *in, uint32_t now) {
    if (!in || in->host_released) return 0;
    uint32_t w = 0;
    if (host_wrote_recently(in, now)) w = DG_QUIET_MS - (uint32_t)(now - in->last_host_write);
    if (host_reading(in, now)) {
        uint32_t r = DG_READ_QUIET_MS - (uint32_t)(now - in->last_host_read);
        if (r > w) w = r;
    }
    return w;
}

dg_result_t dg_writer_take(dg_writer_t *w, uint32_t owner, bool *outer) {
    if (outer) *outer = false;
    if (!w || !owner) return DG_BUSY_WRITER;
    if (w->owner == 0) {
        w->owner = owner;
        w->depth = 1;
        if (outer) *outer = true;
        return DG_GO;
    }
    if (w->owner != owner) return DG_BUSY_WRITER;
    w->depth++;
    return DG_GO;
}

bool dg_writer_give(dg_writer_t *w, uint32_t owner) {
    if (!w || !owner || w->owner != owner || w->depth == 0) return false;
    if (--w->depth) return false;
    w->owner = 0;
    return true;
}

void dg_media_changed(dg_media_t *m) { __atomic_store_n(&m->changed, true, __ATOMIC_RELEASE); }

dg_cmd_t dg_media_gate(dg_media_t *m, bool present, bool ready) {
    if (!present) return DG_CMD_NO_MEDIUM;
    if (!ready) return DG_CMD_BUSY;
    if (__atomic_exchange_n(&m->changed, false, __ATOMIC_ACQ_REL)) return DG_CMD_CHANGED;
    return DG_CMD_OK;
}
