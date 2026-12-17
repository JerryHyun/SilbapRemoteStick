/* Pure BOOT-button decision logic. See button_policy.h. */
#include "button_policy.h"

void bp_reset(bp_state_t *st) {
    if (!st) return;
    st->cleared = false;
}

bp_action_t bp_on_release(unsigned ms) {
    /* A bounce is not a press; a hold past 1 s was handled while held (bp_on_hold) and must not also refresh. */
    if (ms < BP_DEBOUNCE_MS) return BP_NONE;
    if (ms < BP_REFRESH_MAX_MS) return BP_REFRESH;
    if (ms >= BP_FACTORY_RESET_MS && ms < BP_RESET_CANCEL_MS) return BP_FACTORY_RESET;
    return BP_NONE;
}

bp_action_t bp_on_hold(bp_state_t *st, unsigned ms) {
    if (!st) return BP_NONE;
    if (ms >= BP_PAIR_MS && !st->cleared) {
        st->cleared = true;
        return BP_PAIR;
    }
    return BP_NONE;
}

bp_phase_t bp_phase(unsigned ms) {
    if (ms >= BP_RESET_CANCEL_MS) return BP_PH_CANCELLED;
    if (ms >= BP_FACTORY_RESET_MS) return BP_PH_RELEASE;
    if (ms >= BP_RESET_RING_MS) return BP_PH_RESET_RING;
    if (ms >= BP_RING_MS && ms < BP_PAIR_MS) return BP_PH_PAIR_RING;
    return BP_PH_NONE;
}
