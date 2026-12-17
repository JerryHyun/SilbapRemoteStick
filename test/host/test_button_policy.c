#include "t.h"
#include "button_policy.h"

/* A short press refreshes; a bounce does not. */
static void test_release_short(void) {
    T_EQ_INT(bp_on_release(300), BP_REFRESH);
    T_EQ_INT(bp_on_release(BP_DEBOUNCE_MS), BP_REFRESH);              /* exactly at the debounce floor */
    T_EQ_INT(bp_on_release(BP_REFRESH_MAX_MS - 1), BP_REFRESH);       /* just under 1 s */
}

/* A long press below 15 s does nothing on release: bp_on_hold() owns the 2 s one. */
static void test_release_long(void) {
    T_EQ_INT(bp_on_release(BP_REFRESH_MAX_MS), BP_NONE);              /* exactly 1 s */
    T_EQ_INT(bp_on_release(1500), BP_NONE);
    T_EQ_INT(bp_on_release(BP_PAIR_MS), BP_NONE);
    T_EQ_INT(bp_on_release(7999), BP_NONE);
    T_EQ_INT(bp_on_release(BP_RESET_RING_MS), BP_NONE);               /* letting go in the red ring cancels */
    T_EQ_INT(bp_on_release(14999), BP_NONE);                          /* one ms short of the reset */
}

/* The reset runs when the button is RELEASED in [15 s, 20 s): nothing is erased while it is down. */
static void test_release_resets(void) {
    T_EQ_INT(bp_on_release(15000), BP_FACTORY_RESET);
    T_EQ_INT(bp_on_release(17500), BP_FACTORY_RESET);
    T_EQ_INT(bp_on_release(19999), BP_FACTORY_RESET);
    T_EQ_INT(bp_on_release(20000), BP_NONE);                          /* held 5 s past 15 s: cancelled */
    T_EQ_INT(bp_on_release(60000), BP_NONE);
    T_EQ_INT(bp_on_release(0xFFFFFFFFu), BP_NONE);                    /* huge: no overflow, still NONE */
}

/* Bounce is still just a release: no action. */
static void test_release_edges(void) {
    T_EQ_INT(bp_on_release(0), BP_NONE);                              /* no press at all */
    T_EQ_INT(bp_on_release(1), BP_NONE);                              /* contact bounce */
    T_EQ_INT(bp_on_release(BP_DEBOUNCE_MS - 1), BP_NONE);
}

/* Holding reports BP_PAIR once at 2 s and never anything else (the reset has no hold action any more). */
static void test_hold_pair_only(void) {
    bp_state_t st = { false };
    T_EQ_INT(bp_on_hold(&st, 0), BP_NONE);
    T_EQ_INT(bp_on_hold(&st, 1000), BP_NONE);
    T_EQ_INT(bp_on_hold(&st, 1999), BP_NONE);
    T_EQ_INT(bp_on_hold(&st, 2000), BP_PAIR);
    T_EQ_INT(bp_on_hold(&st, 2001), BP_NONE);
    T_EQ_INT(bp_on_hold(&st, 15000), BP_NONE);                        /* no erase while held */
    T_EQ_INT(bp_on_hold(&st, 25000), BP_NONE);
    T_EQ_INT(bp_on_hold(&st, 0xFFFFFFFFu), BP_NONE);
}

/* A single poll that jumps past 2 s still reports the pair once. */
static void test_hold_big_jump(void) {
    bp_state_t st = { false };
    T_EQ_INT(bp_on_hold(&st, 16000), BP_PAIR);
    T_EQ_INT(bp_on_hold(&st, 16001), BP_NONE);
}

/* bp_reset starts a new press: the pair fires again. */
static void test_reset_rearms(void) {
    bp_state_t st = { false };
    T_EQ_INT(bp_on_hold(&st, 2000), BP_PAIR);
    bp_reset(&st);
    T_EQ_INT(bp_on_hold(&st, 1000), BP_NONE);
    T_EQ_INT(bp_on_hold(&st, 2000), BP_PAIR);
    bp_state_t dirty = { true };
    bp_reset(&dirty);
    T_EQ_INT(bp_on_hold(&dirty, 2000), BP_PAIR);
    bp_reset(NULL);
    T_EQ_INT(bp_on_hold(NULL, 5000), BP_NONE);
}

/* The feedback phases and their exact edges: ring 1-2 s, quiet 2-8 s, red ring 8-15 s, release 15-20 s, cancel. */
static void test_phase(void) {
    T_EQ_INT(bp_phase(0), BP_PH_NONE);
    T_EQ_INT(bp_phase(999), BP_PH_NONE);
    T_EQ_INT(bp_phase(1000), BP_PH_PAIR_RING);
    T_EQ_INT(bp_phase(1999), BP_PH_PAIR_RING);
    T_EQ_INT(bp_phase(2000), BP_PH_NONE);
    T_EQ_INT(bp_phase(7999), BP_PH_NONE);
    T_EQ_INT(bp_phase(8000), BP_PH_RESET_RING);
    T_EQ_INT(bp_phase(14999), BP_PH_RESET_RING);
    T_EQ_INT(bp_phase(15000), BP_PH_RELEASE);
    T_EQ_INT(bp_phase(19999), BP_PH_RELEASE);
    T_EQ_INT(bp_phase(20000), BP_PH_CANCELLED);
    T_EQ_INT(bp_phase(0xFFFFFFFFu), BP_PH_CANCELLED);
}

int main(void) {
    T_RUN(test_release_short);
    T_RUN(test_release_long);
    T_RUN(test_release_resets);
    T_RUN(test_release_edges);
    T_RUN(test_hold_pair_only);
    T_RUN(test_hold_big_jump);
    T_RUN(test_reset_rearms);
    T_RUN(test_phase);
    T_DONE();
}
