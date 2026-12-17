/* Scene selection, priorities, durations, LED patterns and dimming: pure. See lcd_scene.h. */
#include "lcd_scene.h"

#include <string.h>

#include "button_policy.h"
#include "card_layout.h"

#define RGB_YELLOW 0xFFA000u
#define RGB_GREEN  0x00FF00u
#define RGB_BLUE   0x0000FFu
#define RGB_RED    0xFF0000u

void ls_init(lcd_state_t *st, uint8_t rot) {
    memset(st, 0, sizeof *st);
    st->rot = rot & 3u;
}

uint8_t ls_rot_next(uint8_t rot) { return (uint8_t)((rot + 1u) & 3u); }

static uint32_t notice_ms(uint8_t ev) {
    switch (ev) {
    case LE_DONE:        return LS_DONE_MS;
    case LE_FAILED:      return LS_FAILED_MS;
    case LE_WRONG_CODE:  return LS_WRONG_CODE_MS;
    case LE_CONNECTED:   return LS_CONNECTED_MS;
    case LE_REFRESH:     return LS_REFRESH_MS;
    case LE_WIFI_FAILED: return LS_WIFI_FAILED_MS;
    default:             return 0;
    }
}

void ls_event(lcd_state_t *st, lcd_event_t ev, uint32_t now) {
    st->quiet_since = now;                    /* any event wakes the backlight */
    st->quiet_valid = true;
    uint32_t ms = notice_ms((uint8_t)ev);
    if (!ms) return;                          /* LE_ACTIVITY: nothing to show */
    st->notice = (uint8_t)ev;
    st->notice_start = now;
    st->notice_until = now + ms;
}

static bool notice_live(const lcd_state_t *st, uint32_t now) {
    return st->notice && (int32_t)(now - st->notice_until) < 0;
}

bool ls_is_idle_scene(uint8_t id) { return id == SC_IDLE || id == SC_IDLE_APP; }

/* The scene the system alone calls for, before the button and the refresh notice. */
static uint8_t base_scene(lcd_state_t *st, const lcd_in_t *in, uint32_t now, bool *from_notice) {
    *from_notice = false;
    bool live = notice_live(st, now);
    uint8_t ev = live ? st->notice : 0;
    bool work = in->receiving || in->busy != LS_BUSY_NONE;

    if (in->booting) return SC_BOOT;
    if (in->identify) return SC_IDENTIFY;
    if (in->pair == LS_PAIR_CODE) return SC_CODE;
    if (ev == LE_WRONG_CODE) { *from_notice = true; return SC_WRONG_CODE; }
    if (ev == LE_CONNECTED)  { *from_notice = true; return SC_CONNECTED; }
    if (in->receiving) return SC_RECEIVING;
    if (in->busy == LS_BUSY_PREP) return SC_PREPARING;
    if (in->busy == LS_BUSY_DISK) return SC_BUSY_DISK;
    if (!work && (ev == LE_DONE || ev == LE_FAILED)) { *from_notice = true; return ev == LE_DONE ? SC_DONE : SC_FAILED; }
    if (in->pair == LS_PAIR_OPEN) return SC_PAIR_OPEN;
    if (in->wifi == LS_WIFI_CONNECTING) return SC_WIFI_CONNECTING;
    if (ev == LE_WIFI_FAILED) { *from_notice = true; return SC_WIFI_FAILED; }
    if (in->card == LS_CARD_NONE) return SC_NO_CARD;
    if (in->card == LS_CARD_UNREADABLE) return SC_CARD_UNREADABLE;
    if (in->card == LS_CARD_READONLY) return SC_CARD_READONLY;
    return in->apps ? SC_IDLE_APP : SC_IDLE;
}

lcd_scene_t ls_select(lcd_state_t *st, const lcd_in_t *in, uint32_t now) {
    lcd_scene_t s;
    memset(&s, 0, sizeof s);
    s.rot = st->rot;
    memcpy(s.stick, in->id, sizeof s.stick - 1);
    s.stick_rgb = in->stick_rgb;

    /* New work starts: an old done / failed notice must not linger over it. */
    if ((in->receiving || in->busy != LS_BUSY_NONE) && (st->notice == LE_DONE || st->notice == LE_FAILED)) {
        st->notice = 0;
    }
    if (st->notice && !notice_live(st, now)) st->notice = 0;
    if (in->btn_down) { st->quiet_since = now; st->quiet_valid = true; }   /* a press wakes the backlight */

    bool from_notice = false;
    uint8_t id = base_scene(st, in, now, &from_notice);
    bool refresh_notice = notice_live(st, now) && st->notice == LE_REFRESH;

    /* Priority 2: the button.  (Above everything but the firmware error.) */
    bp_phase_t ph = in->btn_down ? bp_phase(in->btn_ms) : BP_PH_NONE;
    if (ph == BP_PH_PAIR_RING) {
        id = SC_HOLD_PAIR;
        s.ring = (uint16_t)((in->btn_ms - BP_RING_MS) * 1000u / (BP_PAIR_MS - BP_RING_MS));
    } else if (ph == BP_PH_RESET_RING) {
        id = SC_HOLD_RESET;
        uint32_t span = BP_FACTORY_RESET_MS - BP_RESET_RING_MS;
        s.ring = (uint16_t)((in->btn_ms - BP_RESET_RING_MS) * 1000u / span);
        s.value = (BP_FACTORY_RESET_MS - in->btn_ms + 999u) / 1000u;       /* 7 .. 1 */
    } else if (ph == BP_PH_RELEASE) {
        id = SC_RELEASE_RESET;
        s.ring = (uint16_t)((BP_RESET_CANCEL_MS - in->btn_ms) * 1000u / (BP_RESET_CANCEL_MS - BP_FACTORY_RESET_MS));
    } else if (refresh_notice && !in->booting) {
        id = SC_REFRESH;
        from_notice = true;
    }
    /* BP_PH_CANCELLED and the quiet stretches fall through to the base scene: "the scene returns". */

    if (in->release_prompt) {                                              /* a restart waits for the button */
        id = SC_RELEASE_RESET;
        s.ring = 1000;
    }

    if (in->fw_error) id = SC_ERROR;                                       /* priority 1 */

    s.id = id;
    switch (id) {
    case SC_CODE:
        s.value = in->passkey % 1000000u;
        s.ring = (uint16_t)((in->code_secs > 60 ? 60u : in->code_secs) * 1000u / 60u);
        break;
    case SC_PAIR_OPEN:
        s.value = in->pair_secs;
        s.anim = (uint8_t)((now / 400u) % 3u);
        break;
    case SC_RECEIVING:
        s.value = in->percent > 100 ? 100 : in->percent;
        s.ring = (uint16_t)(s.value * 10u);
        break;
    case SC_ERROR:
        s.value = in->fw_error;
        break;
    case SC_IDLE_APP:
        s.app_badge = true;
        break;
    case SC_BOOT: case SC_BUSY_DISK: case SC_PREPARING: case SC_WIFI_CONNECTING:
        s.anim = (uint8_t)((now / 400u) % 3u);
        break;
    case SC_IDENTIFY:
        s.anim = (uint8_t)((now / 500u) & 1u);                              /* 0.5 s: colour, then ID on black */
        break;
    default:
        break;
    }
    if (from_notice) s.age_ms = now - st->notice_start;

    /* The dimming clock: a scene change is something to look at. */
    if (id != st->last_id || !st->quiet_valid) {
        st->last_id = id;
        st->quiet_since = now;
        st->quiet_valid = true;
    }
    return s;
}

ls_action_t ls_short_press(lcd_state_t *st, const lcd_in_t *in, uint32_t now) {
    bool fn;
    lcd_in_t calm = *in;
    calm.btn_down = false;
    uint8_t id = base_scene(st, &calm, now, &fn);
    st->quiet_since = now;
    st->quiet_valid = true;
    if (in->fw_error) return LS_ACT_NONE;
    if (id == SC_PAIR_OPEN || id == SC_CODE) {
        st->rot = ls_rot_next(st->rot);
        return LS_ACT_ROTATE;
    }
    ls_event(st, LE_REFRESH, now);
    return LS_ACT_REFRESH;
}

int ls_backlight(const lcd_state_t *st, uint32_t now) {
    if (ls_is_idle_scene(st->last_id) && st->quiet_valid && now - st->quiet_since >= LS_DIM_AFTER_MS) {
        return LS_DIM_PERCENT;
    }
    return 100;
}

uint8_t ls_card_class(bool sd_ok, bool fs_ok, uint32_t missing_ms, int card_state, bool read_only) {
    if (sd_ok) {
        if (!fs_ok) return LS_CARD_UNREADABLE;              /* in the slot, volume not mounted */
        return read_only ? LS_CARD_READONLY : LS_CARD_OK;
    }
    if (missing_ms < LS_CARD_HOLD_MS) return LS_CARD_OK;    /* a re-mount blip is not worth a picture */
    switch (card_state) {
    case CARD_NO_CARD: return LS_CARD_NONE;
    case CARD_OK:                                           /* classified fine: being mounted right now, unless the */
        return missing_ms < LS_CARD_MOUNT_MS ? LS_CARD_OK : LS_CARD_UNREADABLE;   /* mount keeps failing (review-3) */
    default:           return LS_CARD_UNREADABLE;           /* exFAT/NTFS, no table, too big, broken, unreadable */
    }
}

/* ---- the LED: one pattern per scene, from the scene and the time only ---- */

/* n pulses of 200 ms with 200 ms gaps, counted from age; dark afterwards. */
static bool pulses(uint32_t age, unsigned n) { return age < n * 400u && (age % 400u) < 200u; }
/* A steady blink: period_ms, lit for the first half. */
static bool blink(uint32_t now, uint32_t period) { return (now % period) < period / 2u; }

uint32_t ls_led(const lcd_scene_t *s, uint32_t now) {
    switch (s->id) {
    case SC_BOOT:             return RGB_YELLOW;
    case SC_IDLE: case SC_IDLE_APP: return RGB_GREEN;
    case SC_PAIR_OPEN:        return blink(now, 1000u) ? RGB_BLUE : 0;
    case SC_CODE:             return RGB_BLUE;
    case SC_WRONG_CODE:       return pulses(s->age_ms, 2) ? RGB_RED : 0;
    case SC_CONNECTED:        return pulses(s->age_ms, 2) ? RGB_GREEN : 0;
    case SC_RECEIVING: case SC_BUSY_DISK: return RGB_YELLOW;
    case SC_PREPARING:        return blink(now, 2000u) ? RGB_YELLOW : 0;      /* slow */
    case SC_DONE:             return pulses(s->age_ms, 1) ? RGB_GREEN : 0;
    case SC_FAILED:           return pulses(s->age_ms, 2) ? RGB_RED : 0;
    case SC_NO_CARD:          return RGB_RED;
    case SC_CARD_UNREADABLE: case SC_CARD_READONLY: return blink(now, 1000u) ? RGB_YELLOW : 0;
    case SC_WIFI_CONNECTING:  return blink(now, 1000u) ? RGB_BLUE : 0;
    case SC_WIFI_FAILED:      return pulses(s->age_ms, 2) ? RGB_RED : 0;
    case SC_IDENTIFY:         return blink(now, 500u) ? s->stick_rgb : 0;     /* 2 Hz, the stick's own colour */
    case SC_REFRESH:          return s->age_ms < 300u ? 0 : RGB_GREEN;        /* off once, then back on */
    case SC_HOLD_PAIR:        return RGB_BLUE;
    case SC_HOLD_RESET:       return blink(now, 500u) ? RGB_RED : 0;
    case SC_RELEASE_RESET:    return RGB_RED;
    case SC_ERROR:            return blink(now, 200u) ? RGB_RED : 0;          /* fast */
    default:                  return 0;
    }
}
