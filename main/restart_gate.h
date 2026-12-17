#pragma once
/* When may the firmware restart itself? Pure decision logic, host-tested by test/host/test_restart_gate.c;
 * main/safe_restart.c samples the pin and calls it. No ESP-IDF, no globals, no allocation.
 *
 * Why: the only button on the T-Dongle-S3 is GPIO0, a strapping pin. If it is low when the chip comes out of
 * reset, the ROM enters download mode: the LCD stays dark and the disk never appears, which looks like a dead
 * stick. Every firmware-initiated restart (factory reset after a 15 s hold, later: after card preparation) starts
 * while the user may still be holding that button, so it must first ask the user to let go and wait until the
 * button has been released for RG_RELEASE_STABLE_MS. Whether a software reset re-samples GPIO0 on this chip is not
 * verified on hardware; waiting costs nothing and removes the question.
 *
 * Rules:
 *   - button pressed                                      -> RG_WAIT_RELEASE (show the release prompt)
 *   - button released for less than RG_RELEASE_STABLE_MS  -> RG_SETTLING (a bounce must not count as a release)
 *   - button released for RG_RELEASE_STABLE_MS or more     -> RG_RESTART
 * A press during settling starts the wait again. There is no upper bound: a button that never comes up (held on
 * purpose, or stuck) keeps the firmware running rather than dropping it into download mode. Times are ms on one
 * monotonic clock; ages are computed with unsigned subtraction, so a 32-bit wrap is harmless. */
#include <stdbool.h>
#include <stdint.h>

#define RG_RELEASE_STABLE_MS 200u

typedef enum {
    RG_WAIT_RELEASE = 0,   /* the button is down: show "release" and keep waiting */
    RG_SETTLING,           /* up, but not long enough to trust */
    RG_RESTART,            /* safe to restart now */
} rg_decision_t;

/* Caller-owned. rg_begin() before the first rg_step(). */
typedef struct {
    bool up;               /* the last sample saw the button released */
    uint32_t up_since;     /* when that release started */
} rg_state_t;

/* Starts a wait. Nothing is assumed about the button: the first rg_step() decides. NULL is ignored. */
void rg_begin(rg_state_t *st);

/* One sample: pressed is the debounced-or-raw pin reading (true = held), now the current time in ms.
 * NULL st returns RG_WAIT_RELEASE (never restart on bad input). */
rg_decision_t rg_step(rg_state_t *st, bool pressed, uint32_t now);
