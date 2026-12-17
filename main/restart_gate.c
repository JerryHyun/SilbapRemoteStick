/* Pure release-before-restart rule. See restart_gate.h. */
#include "restart_gate.h"

void rg_begin(rg_state_t *st) {
    if (!st) return;
    st->up = false;
    st->up_since = 0;
}

rg_decision_t rg_step(rg_state_t *st, bool pressed, uint32_t now) {
    if (!st) return RG_WAIT_RELEASE;
    if (pressed) {
        st->up = false;
        return RG_WAIT_RELEASE;
    }
    if (!st->up) {
        st->up = true;
        st->up_since = now;
    }
    return (uint32_t)(now - st->up_since) >= RG_RELEASE_STABLE_MS ? RG_RESTART : RG_SETTLING;
}
