#include "t.h"
#include "restart_gate.h"

/* The factory-reset case: the user is still holding the button when the restart is asked for. */
static void test_held_then_released(void) {
    rg_state_t st; rg_begin(&st);
    T_EQ_INT(rg_step(&st, true, 15000), RG_WAIT_RELEASE);
    T_EQ_INT(rg_step(&st, true, 18000), RG_WAIT_RELEASE);             /* held on: never restarts */
    T_EQ_INT(rg_step(&st, false, 18010), RG_SETTLING);
    T_EQ_INT(rg_step(&st, false, 18010 + RG_RELEASE_STABLE_MS - 1), RG_SETTLING);
    T_EQ_INT(rg_step(&st, false, 18010 + RG_RELEASE_STABLE_MS), RG_RESTART);
}

/* Not pressed at all (a restart asked for by the app later): restarts after the settle time, no prompt. */
static void test_never_pressed(void) {
    rg_state_t st; rg_begin(&st);
    T_EQ_INT(rg_step(&st, false, 100), RG_SETTLING);
    T_EQ_INT(rg_step(&st, false, 100 + RG_RELEASE_STABLE_MS), RG_RESTART);
}

/* A bounce during settling is a press: the settle time starts again from the next release. */
static void test_bounce_restarts_settle(void) {
    rg_state_t st; rg_begin(&st);
    T_EQ_INT(rg_step(&st, false, 0), RG_SETTLING);
    T_EQ_INT(rg_step(&st, false, 150), RG_SETTLING);
    T_EQ_INT(rg_step(&st, true, 160), RG_WAIT_RELEASE);
    T_EQ_INT(rg_step(&st, false, 170), RG_SETTLING);
    T_EQ_INT(rg_step(&st, false, 170 + RG_RELEASE_STABLE_MS - 1), RG_SETTLING);
    T_EQ_INT(rg_step(&st, false, 170 + RG_RELEASE_STABLE_MS), RG_RESTART);
}

/* A held button is never a restart, however long. */
static void test_stuck_button_never_restarts(void) {
    rg_state_t st; rg_begin(&st);
    for (uint32_t t = 0; t < 3600000u; t += 997) T_EQ_INT(rg_step(&st, true, t), RG_WAIT_RELEASE);
}

/* The 32-bit millisecond clock wraps after ~49 days: ages, not stamps. */
static void test_wrap(void) {
    rg_state_t st; rg_begin(&st);
    uint32_t t0 = 0xFFFFFFF0u;
    T_EQ_INT(rg_step(&st, false, t0), RG_SETTLING);
    T_EQ_INT(rg_step(&st, false, t0 + 100), RG_SETTLING);            /* wrapped to 84 */
    T_EQ_INT(rg_step(&st, false, t0 + RG_RELEASE_STABLE_MS), RG_RESTART);
}

static void test_null(void) {
    rg_begin(NULL);
    T_EQ_INT(rg_step(NULL, false, 1000000), RG_WAIT_RELEASE);
}

int main(void) {
    T_RUN(test_held_then_released); T_RUN(test_never_pressed); T_RUN(test_bounce_restarts_settle);
    T_RUN(test_stuck_button_never_restarts); T_RUN(test_wrap); T_RUN(test_null);
    T_DONE();
}
