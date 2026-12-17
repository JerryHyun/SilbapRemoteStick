#include "t.h"
#include "disk_gate.h"

static dg_input_t in(uint32_t last_write) {
    dg_input_t i = { .disk_ok = true, .stick_busy = false, .host_released = false, .last_host_write = last_write };
    return i;
}

/* A write from the host inside the quiet window refuses the change; outside it, the change may go. */
static void test_quiet_window(void) {
    dg_input_t i = in(10000);
    T_EQ_INT(dg_decide(&i, 10000), DG_BUSY_HOST);
    T_EQ_INT(dg_decide(&i, 10000 + DG_QUIET_MS - 1), DG_BUSY_HOST);
    T_EQ_INT(dg_decide(&i, 10000 + DG_QUIET_MS), DG_GO);
    T_EQ_INT(dg_wait_ms(&i, 11000), DG_QUIET_MS - 1000);
    T_EQ_INT(dg_wait_ms(&i, 10000 + DG_QUIET_MS), 0);
    i = in(0);                                                   /* the host never wrote: reads never block */
    T_EQ_INT(dg_decide(&i, 50), DG_GO);
}

/* Eject (or ALLOW after PREVENT) is the host letting go: no need to wait out the window. */
static void test_eject_shortens_wait(void) {
    dg_host_t h; dg_host_attach(&h);
    dg_host_write(&h);
    dg_input_t i = in(20000);
    i.host_released = h.released;
    T_EQ_INT(dg_decide(&i, 20100), DG_BUSY_HOST);
    dg_host_start_stop(&h, false, true);                         /* START STOP UNIT: eject */
    i.host_released = h.released;
    T_EQ_INT(dg_decide(&i, 20100), DG_GO);
    T_EQ_INT(dg_wait_ms(&i, 20100), 0);
    /* a write after the eject means the host took the disk back */
    dg_host_write(&h); i.host_released = h.released; i.last_host_write = 20200;
    T_EQ_INT(dg_decide(&i, 20300), DG_BUSY_HOST);
    /* a new enumeration forgets an old eject */
    dg_host_start_stop(&h, false, true); dg_host_attach(&h);
    T_CHECK(!h.released);
}

static void test_prevent_allow(void) {
    dg_host_t h; dg_host_attach(&h);
    dg_host_prevent_allow(&h, false);                            /* ALLOW alone: noise */
    T_CHECK(!h.released);
    dg_host_prevent_allow(&h, true);
    T_CHECK(!h.released); T_CHECK(h.prevent);
    dg_host_prevent_allow(&h, false);                            /* ALLOW after PREVENT: let go */
    T_CHECK(h.released); T_CHECK(!h.prevent);
    dg_host_prevent_allow(&h, true);                             /* PREVENT again: holds it again */
    T_CHECK(!h.released);
    dg_host_start_stop(&h, false, true); T_CHECK(h.released);
    dg_host_start_stop(&h, true, true);  T_CHECK(!h.released);   /* load */
    dg_host_start_stop(&h, false, false); T_CHECK(!h.released);  /* stop without eject: not a release */
}

/* Order of the rules: no disk and a busy stick win over everything, even an eject. */
static void test_order(void) {
    dg_input_t i = in(0);
    i.disk_ok = false; i.host_released = true;
    T_EQ_INT(dg_decide(&i, 1), DG_NO_DISK);
    i.disk_ok = true; i.stick_busy = true;
    T_EQ_INT(dg_decide(&i, 1), DG_BUSY_STICK);
    T_EQ_INT(dg_decide(NULL, 1), DG_NO_DISK);
}

/* Two writers are serialised: the second is refused (never queued); the owner may nest. */
static void test_two_writers(void) {
    dg_writer_t w = {0, 0};
    bool outer = false;
    T_EQ_INT(dg_writer_take(&w, 7, &outer), DG_GO); T_CHECK(outer);
    T_EQ_INT(dg_writer_take(&w, 9, &outer), DG_BUSY_WRITER); T_CHECK(!outer);
    T_EQ_INT(dg_writer_take(&w, 7, &outer), DG_GO); T_CHECK(!outer);   /* nested step of the same writer */
    T_CHECK(!dg_writer_give(&w, 9));                             /* a stranger cannot release it */
    T_CHECK(!dg_writer_give(&w, 7));                             /* inner level */
    T_EQ_INT(dg_writer_take(&w, 9, NULL), DG_BUSY_WRITER);
    T_CHECK(dg_writer_give(&w, 7));                              /* outermost: free again */
    T_CHECK(!dg_writer_give(&w, 7));                             /* double release: nothing */
    T_EQ_INT(dg_writer_take(&w, 9, &outer), DG_GO); T_CHECK(outer);
    T_EQ_INT(dg_writer_take(&w, 0, NULL), DG_BUSY_WRITER);       /* owner 0 is not an owner */
    T_EQ_INT(dg_writer_take(NULL, 1, NULL), DG_BUSY_WRITER);
}

/* review-2 I2: the machine is reading (loading a design, mounting the disk): a detach now would fail its read. Reads
 * within DG_READ_QUIET_MS refuse; a host that reads without a pause for DG_READ_CAP_MS is polling, not loading, and
 * would starve every send: then reads no longer count. */
static void test_reads_count(void) {
    dg_reads_t r = {0, 0};
    dg_host_read(&r, 5000);
    dg_input_t i = in(0);
    i.last_host_read = r.last; i.read_burst_start = r.burst_start;
    T_EQ_INT(dg_decide(&i, 5000), DG_BUSY_HOST);
    T_EQ_INT(dg_decide(&i, 5000 + DG_READ_QUIET_MS - 1), DG_BUSY_HOST);
    T_EQ_INT(dg_decide(&i, 5000 + DG_READ_QUIET_MS), DG_GO);
    T_CHECK(dg_wait_ms(&i, 5200) > 0);
    /* continuous reads, each gap shorter than the quiet window: one burst */
    for (uint32_t t = 5000; t <= 5000 + DG_READ_CAP_MS - 500; t += 200) dg_host_read(&r, t);
    i.last_host_read = r.last; i.read_burst_start = r.burst_start;
    T_EQ_INT(r.burst_start, 5000);
    T_EQ_INT(dg_decide(&i, r.last + 100), DG_BUSY_HOST);
    T_EQ_INT(dg_decide(&i, 5000 + DG_READ_CAP_MS + 100), DG_GO);   /* 600 ms after a read, but polling: the cap lets the send through */
    /* a pause ends the burst; the next read starts a new one */
    dg_host_read(&r, 5000 + DG_READ_CAP_MS + 5000);
    T_EQ_INT(r.burst_start, 5000 + DG_READ_CAP_MS + 5000);
    /* an eject still wins */
    i.last_host_read = r.last; i.read_burst_start = r.burst_start; i.host_released = true;
    T_EQ_INT(dg_decide(&i, r.last), DG_GO);
}

static void test_wrap(void) {
    dg_input_t i = in(0xFFFFFF00u);
    T_EQ_INT(dg_decide(&i, 0x100), DG_BUSY_HOST);                /* 512 ms later, across the wrap */
    T_EQ_INT(dg_decide(&i, 0xFFFFFF00u + DG_QUIET_MS), DG_GO);
}

/* review-3 I2: a card swapped without unplugging the stick. The host must not keep the old card's FAT: every
 * command answers NO MEDIUM while the slot is empty, and the first command after the new card is served reports
 * UNIT ATTENTION "medium may have changed" (06/28/00) once, whichever command it is. */
static void test_media_change(void) {
    dg_media_t m = {0};
    T_EQ_INT(dg_media_gate(&m, true, true), DG_CMD_OK);            /* boot card: nothing to report */
    T_EQ_INT(dg_media_gate(&m, false, false), DG_CMD_NO_MEDIUM);   /* pulled */
    dg_media_changed(&m);                                          /* a new card is mounted */
    T_EQ_INT(dg_media_gate(&m, true, false), DG_CMD_BUSY);         /* not served yet: no attention consumed */
    T_EQ_INT(dg_media_gate(&m, true, true), DG_CMD_CHANGED);       /* the first command (TUR, READ or WRITE) */
    T_EQ_INT(dg_media_gate(&m, true, true), DG_CMD_OK);            /* once */
    /* a second swap before the host asked anything still reports once */
    dg_media_changed(&m); dg_media_changed(&m);
    T_EQ_INT(dg_media_gate(&m, false, false), DG_CMD_NO_MEDIUM);
    T_EQ_INT(dg_media_gate(&m, true, true), DG_CMD_CHANGED);
    T_EQ_INT(dg_media_gate(&m, true, true), DG_CMD_OK);
}

int main(void) {
    T_RUN(test_media_change);
    T_RUN(test_quiet_window); T_RUN(test_eject_shortens_wait); T_RUN(test_prevent_allow);
    T_RUN(test_order); T_RUN(test_two_writers); T_RUN(test_wrap); T_RUN(test_reads_count);
    T_DONE();
}
