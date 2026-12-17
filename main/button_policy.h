#pragma once
/* BOOT-button (GPIO0) press durations -> actions and feedback phases. Pure decision logic, host-tested by
 * test/host/test_button_policy.c; main/button.c polls the pin and calls these. No ESP-IDF, no globals, no
 * allocation, no floating point.
 *
 * Timings (milliseconds held), the one place they are written down; the LCD scenes (lcd_scene.c) and design.md
 * read the same numbers:
 *
 *   [BP_DEBOUNCE_MS, BP_REFRESH_MAX_MS)   released -> BP_REFRESH (a short press; while the pairing picture or the
 *                                         code is on the glass lcd_scene turns it 90 degrees instead)
 *   BP_RING_MS (1 s) .. BP_PAIR_MS (2 s)  a blue ring fills (phase BP_PH_PAIR_RING)
 *   BP_PAIR_MS (2 s), still held          -> BP_PAIR once: the 5-minute pairing window opens
 *   BP_RESET_RING_MS (8 s) .. 15 s        a red ring fills with the seconds left (BP_PH_RESET_RING); letting go
 *                                         here does nothing
 *   BP_FACTORY_RESET_MS (15 s) .. 20 s    the release-to-reset picture (BP_PH_RELEASE); the reset runs when the
 *                                         button is RELEASED in [15 s, 20 s): bp_on_release -> BP_FACTORY_RESET
 *   BP_RESET_CANCEL_MS (20 s) and longer  the reset is cancelled (BP_PH_CANCELLED): the picture goes back to
 *                                         normal and a release does nothing
 *
 * Nothing is erased while the button is down; the single erase + restart path is button.c's factory_reset(). */
#include <stdbool.h>
#include <stdint.h>

#define BP_DEBOUNCE_MS      50u     /* shorter than this is contact bounce: not a press at all */
#define BP_REFRESH_MAX_MS   1000u   /* a release at or after this is a long press */
#define BP_RING_MS          1000u   /* the pairing ring starts filling (a press is no longer "short") */
#define BP_PAIR_MS          2000u   /* held this long: "connect", the 5-minute pairing window */
#define BP_RESET_RING_MS    8000u   /* the red ring starts: 7 s to go */
#define BP_FACTORY_RESET_MS 15000u  /* the release-to-reset picture appears; letting go now resets */
#define BP_RESET_CANCEL_MS  20000u  /* held 5 s longer: the reset is cancelled */

typedef enum {
    BP_NONE = 0,        /* nothing to do */
    BP_REFRESH,         /* short press: force a refresh (or rotate the picture, the caller's choice) */
    BP_PAIR,            /* 2 s hold: open the pairing window */
    BP_FACTORY_RESET,   /* released in [15 s, 20 s): factory reset */
} bp_action_t;

/* What the picture should say while the button is down (the LCD's own selector reads this too). */
typedef enum {
    BP_PH_NONE = 0,     /* < 1 s, and 2 s .. 8 s: nothing special */
    BP_PH_PAIR_RING,    /* [1 s, 2 s) */
    BP_PH_RESET_RING,   /* [8 s, 15 s) */
    BP_PH_RELEASE,      /* [15 s, 20 s) */
    BP_PH_CANCELLED,    /* >= 20 s */
} bp_phase_t;

/* Caller-owned, so the fire-once flag survives across polls. Zero-initialised or bp_reset() before a press. */
typedef struct {
    bool cleared;   /* BP_PAIR already fired during this press */
} bp_state_t;

/* Clears the flag: call when the button goes down (or on init). NULL is ignored. */
void bp_reset(bp_state_t *st);

/* The button was released after a press that lasted ms milliseconds. Stateless: BP_REFRESH for a short press,
 * BP_FACTORY_RESET for a release in [BP_FACTORY_RESET_MS, BP_RESET_CANCEL_MS), BP_NONE for everything else. */
bp_action_t bp_on_release(unsigned ms);

/* Called repeatedly while the button is held; ms is the duration so far (non-decreasing). Fires BP_PAIR once per
 * press through st. NULL is ignored (returns BP_NONE). */
bp_action_t bp_on_hold(bp_state_t *st, unsigned ms);

/* The feedback phase after ms held. */
bp_phase_t bp_phase(unsigned ms);
