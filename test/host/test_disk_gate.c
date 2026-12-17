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

static void test_wrap(void) {
    dg_input_t i = in(0xFFFFFF00u);
    T_EQ_INT(dg_decide(&i, 0x100), DG_BUSY_HOST);                /* 512 ms later, across the wrap */
    T_EQ_INT(dg_decide(&i, 0xFFFFFF00u + DG_QUIET_MS), DG_GO);
}

int main(void) {
    T_RUN(test_quiet_window); T_RUN(test_eject_shortens_wait); T_RUN(test_prevent_allow);
    T_RUN(test_order); T_RUN(test_two_writers); T_RUN(test_wrap);
    T_DONE();
}
