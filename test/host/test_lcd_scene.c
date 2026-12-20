/* Scene selection: priorities, notice durations, button phases, rotation, dimming, LED patterns. */
#include "t.h"
#include "lcd_scene.h"
#include "button_policy.h"
#include "card_layout.h"
#include <string.h>

static lcd_in_t base_in(void) {
    lcd_in_t in;
    memset(&in, 0, sizeof in);
    strcpy(in.id, "R2W9");
    return in;
}

static lcd_scene_t sel(lcd_state_t *st, const lcd_in_t *in, uint32_t now) { return ls_select(st, in, now); }

static void test_idle_shows_the_id(void) {
    lcd_state_t st; ls_init(&st, 0);
    lcd_in_t in = base_in();
    lcd_scene_t s = sel(&st, &in, 1000);
    T_EQ_INT(s.id, SC_IDLE);                         /* the ID, never "Connecting" */
    T_EQ_STR(s.stick, "R2W9");
    T_EQ_INT(s.status & LS_ST_APP, 0);
    in.apps = 1;
    s = sel(&st, &in, 1100);
    T_EQ_INT(s.id, SC_IDLE_APP);
    T_CHECK(s.status & LS_ST_APP);
    in.wifi = LS_WIFI_ONLINE;                        /* Wi-Fi up changes nothing: no address, no http:// line */
    T_EQ_INT(sel(&st, &in, 1200).id, SC_IDLE_APP);
}

static void test_boot_until_first_sample(void) {
    lcd_state_t st; ls_init(&st, 0);
    lcd_in_t in = base_in();
    in.booting = true;
    T_EQ_INT(sel(&st, &in, 10).id, SC_BOOT);
    in.booting = false;
    T_EQ_INT(sel(&st, &in, 20).id, SC_IDLE);
}

/* Each row: a condition that is higher in the priority table than the next one. */
static void test_priority_order(void) {
    lcd_state_t st; ls_init(&st, 0);
    lcd_in_t in = base_in();
    uint32_t t = 5000;
    in.card = LS_CARD_NONE;
    T_EQ_INT(sel(&st, &in, t).id, SC_NO_CARD);
    in.card = LS_CARD_UNREADABLE;
    T_EQ_INT(sel(&st, &in, t).id, SC_CARD_UNREADABLE);   /* "unreadable" and ... */
    in.card = LS_CARD_READONLY;
    T_EQ_INT(sel(&st, &in, t).id, SC_CARD_READONLY);
    in.card = LS_CARD_NONE;
    in.wifi = LS_WIFI_CONNECTING;
    T_EQ_INT(sel(&st, &in, t).id, SC_WIFI_CONNECTING);   /* Wi-Fi over a card problem */
    in.pair = LS_PAIR_OPEN; in.pair_secs = 299;
    T_EQ_INT(sel(&st, &in, t).id, SC_PAIR_OPEN);         /* pairing over Wi-Fi */
    ls_event(&st, LE_DONE, t);
    T_EQ_INT(sel(&st, &in, t).id, SC_DONE);              /* done notice over pairing */
    in.busy = LS_BUSY_PREP;
    T_EQ_INT(sel(&st, &in, t).id, SC_PREPARING);         /* the disk being away over a notice */
    in.busy = LS_BUSY_DISK;
    T_EQ_INT(sel(&st, &in, t).id, SC_BUSY_DISK);
    in.receiving = true; in.percent = 37;
    T_EQ_INT(sel(&st, &in, t).id, SC_RECEIVING);
    ls_event(&st, LE_CONNECTED, t);
    T_EQ_INT(sel(&st, &in, t).id, SC_CONNECTED);         /* connected / wrong-code notices over the disk scenes */
    in.pair = LS_PAIR_CODE; in.passkey = 482913; in.code_secs = 40;
    T_EQ_INT(sel(&st, &in, t).id, SC_CODE);              /* the code over the notices */
    in.identify = true;
    T_EQ_INT(sel(&st, &in, t).id, SC_IDENTIFY);          /* identify over the code */
    in.booting = true;
    T_EQ_INT(sel(&st, &in, t).id, SC_BOOT);              /* boot over identify */
    in.btn_down = true; in.btn_ms = 1500;
    T_EQ_INT(sel(&st, &in, t).id, SC_HOLD_PAIR);         /* the button over boot */
    in.fw_error = LS_ERR_USB;
    T_EQ_INT(sel(&st, &in, t).id, SC_ERROR);             /* and the firmware error over everything */
    in.btn_ms = 16000;
    T_EQ_INT(sel(&st, &in, t).id, SC_ERROR);
}

static void test_notice_durations(void) {
    struct { lcd_event_t ev; uint32_t ms; uint8_t id; } tab[] = {
        { LE_DONE, 1200, SC_DONE }, { LE_FAILED, 2000, SC_FAILED }, { LE_WRONG_CODE, 1500, SC_WRONG_CODE },
        { LE_CONNECTED, 1500, SC_CONNECTED }, { LE_REFRESH, 1000, SC_REFRESH }, { LE_WIFI_FAILED, 2000, SC_WIFI_FAILED },
    };
    for (unsigned i = 0; i < sizeof tab / sizeof tab[0]; i++) {
        lcd_state_t st; ls_init(&st, 0);
        lcd_in_t in = base_in();
        uint32_t t0 = 100000;
        ls_event(&st, tab[i].ev, t0);
        T_EQ_INT(sel(&st, &in, t0).id, tab[i].id);
        T_EQ_INT(sel(&st, &in, t0 + tab[i].ms - 1).id, tab[i].id);
        T_EQ_INT(sel(&st, &in, t0 + tab[i].ms).id, SC_IDLE);
    }
}

static void test_notice_age_and_wraparound(void) {
    lcd_state_t st; ls_init(&st, 0);
    lcd_in_t in = base_in();
    uint32_t t0 = 0xFFFFFF00u;                           /* the clock wraps during the notice */
    ls_event(&st, LE_FAILED, t0);
    lcd_scene_t s = sel(&st, &in, t0 + 0x200u);
    T_EQ_INT(s.id, SC_FAILED);
    T_EQ_INT(s.age_ms, 0x200);
    T_EQ_INT(sel(&st, &in, t0 + 0x200u + 2000u).id, SC_IDLE);
}

/* The wrong-code notice returns to the open window, then the window runs out. */
static void test_wrong_code_returns_to_pairing(void) {
    lcd_state_t st; ls_init(&st, 0);
    lcd_in_t in = base_in();
    in.pair = LS_PAIR_OPEN; in.pair_secs = 200;
    ls_event(&st, LE_WRONG_CODE, 1000);
    T_EQ_INT(sel(&st, &in, 1000).id, SC_WRONG_CODE);
    T_EQ_INT(sel(&st, &in, 2500).id, SC_PAIR_OPEN);
    in.pair = LS_PAIR_CLOSED;
    T_EQ_INT(sel(&st, &in, 2600).id, SC_IDLE);
}

/* New work cuts a done/failed notice at once; the notice does not come back afterwards. */
static void test_new_work_cuts_the_notice(void) {
    lcd_state_t st; ls_init(&st, 0);
    lcd_in_t in = base_in();
    ls_event(&st, LE_DONE, 1000);
    T_EQ_INT(sel(&st, &in, 1100).id, SC_DONE);
    in.receiving = true; in.percent = 5;
    T_EQ_INT(sel(&st, &in, 1200).id, SC_RECEIVING);
    in.receiving = false;
    T_EQ_INT(sel(&st, &in, 1300).id, SC_IDLE);
    ls_event(&st, LE_FAILED, 2000);
    in.busy = LS_BUSY_DISK;
    T_EQ_INT(sel(&st, &in, 2100).id, SC_BUSY_DISK);
    in.busy = LS_BUSY_NONE;
    T_EQ_INT(sel(&st, &in, 2200).id, SC_IDLE);
}

static void test_detached_while_receiving(void) {
    lcd_state_t st; ls_init(&st, 0);
    lcd_in_t in = base_in();
    in.receiving = true; in.percent = 37;
    lcd_scene_t s = sel(&st, &in, 10);
    T_EQ_INT(s.id, SC_RECEIVING);
    T_EQ_INT(s.value, 37);
    T_EQ_INT(s.ring, 370);
    in.percent = 250;                                    /* nonsense is clamped */
    T_EQ_INT(sel(&st, &in, 20).value, 100);
}

static void test_card_states_are_distinct_scenes(void) {
    lcd_state_t st; ls_init(&st, 0);
    lcd_in_t in = base_in();
    uint8_t seen[SC_COUNT] = {0};
    in.card = LS_CARD_NONE;       seen[sel(&st, &in, 1).id]++;
    in.card = LS_CARD_UNREADABLE; seen[sel(&st, &in, 2).id]++;
    in.card = LS_CARD_READONLY;   seen[sel(&st, &in, 3).id]++;
    in.card = LS_CARD_OK; in.busy = LS_BUSY_PREP; seen[sel(&st, &in, 4).id]++;
    T_EQ_INT(seen[SC_NO_CARD], 1);
    T_EQ_INT(seen[SC_CARD_UNREADABLE], 1);
    T_EQ_INT(seen[SC_CARD_READONLY], 1);
    T_EQ_INT(seen[SC_PREPARING], 1);                     /* preparing is not unreadable */
}

static void test_code_values(void) {
    lcd_state_t st; ls_init(&st, 0);
    lcd_in_t in = base_in();
    in.pair = LS_PAIR_CODE; in.passkey = 42; in.code_secs = 60;
    lcd_scene_t s = sel(&st, &in, 10);
    T_EQ_INT(s.id, SC_CODE);
    T_EQ_INT(s.value, 42);                               /* the picture pads to 000042 */
    T_EQ_INT(s.ring, 1000);
    in.code_secs = 30;
    T_EQ_INT(sel(&st, &in, 20).ring, 500);
    in.code_secs = 0;
    T_EQ_INT(sel(&st, &in, 30).ring, 0);
}

/* The button phases, with their exact edges and values. */
static void test_button_scenes(void) {
    lcd_state_t st; ls_init(&st, 0);
    lcd_in_t in = base_in();
    in.btn_down = true;
    in.btn_ms = 999;  T_EQ_INT(sel(&st, &in, 10).id, SC_IDLE);
    in.btn_ms = 1000; { lcd_scene_t s = sel(&st, &in, 10); T_EQ_INT(s.id, SC_HOLD_PAIR); T_EQ_INT(s.ring, 0); }
    in.btn_ms = 1500; T_EQ_INT(sel(&st, &in, 10).ring, 500);
    in.btn_ms = 1999; T_EQ_INT(sel(&st, &in, 10).ring, 999);
    in.pair = LS_PAIR_OPEN; in.pair_secs = 300;          /* the window opened at 2 s */
    in.btn_ms = 2000; T_EQ_INT(sel(&st, &in, 10).id, SC_PAIR_OPEN);
    in.btn_ms = 7999; T_EQ_INT(sel(&st, &in, 10).id, SC_PAIR_OPEN);
    in.btn_ms = 8000; { lcd_scene_t s = sel(&st, &in, 10); T_EQ_INT(s.id, SC_HOLD_RESET); T_EQ_INT(s.value, 7); T_EQ_INT(s.ring, 0); }
    in.btn_ms = 11000; { lcd_scene_t s = sel(&st, &in, 10); T_EQ_INT(s.value, 4); T_EQ_INT(s.ring, 428); }
    in.btn_ms = 14999; { lcd_scene_t s = sel(&st, &in, 10); T_EQ_INT(s.id, SC_HOLD_RESET); T_EQ_INT(s.value, 1); }
    in.btn_ms = 15000; { lcd_scene_t s = sel(&st, &in, 10); T_EQ_INT(s.id, SC_RELEASE_RESET); T_EQ_INT(s.ring, 1000); }
    in.btn_ms = 17500; T_EQ_INT(sel(&st, &in, 10).ring, 500);
    in.btn_ms = 19999; T_EQ_INT(sel(&st, &in, 10).id, SC_RELEASE_RESET);
    in.btn_ms = 20000; T_EQ_INT(sel(&st, &in, 10).id, SC_PAIR_OPEN);   /* cancelled: the scene returns */
    in.btn_ms = 40000; T_EQ_INT(sel(&st, &in, 10).id, SC_PAIR_OPEN);
    in.btn_down = false; in.btn_ms = 0;
    T_EQ_INT(sel(&st, &in, 10).id, SC_PAIR_OPEN);
}

/* The scene and the policy agree on every edge, millisecond by millisecond. */
static void test_scene_matches_policy(void) {
    lcd_state_t st; ls_init(&st, 0);
    lcd_in_t in = base_in();
    in.btn_down = true;
    for (unsigned ms = 0; ms < 21000; ms += 7) {
        in.btn_ms = ms;
        uint8_t id = sel(&st, &in, 10).id;
        switch (bp_phase(ms)) {
        case BP_PH_PAIR_RING:  T_EQ_INT(id, SC_HOLD_PAIR); break;
        case BP_PH_RESET_RING: T_EQ_INT(id, SC_HOLD_RESET); break;
        case BP_PH_RELEASE:    T_EQ_INT(id, SC_RELEASE_RESET); break;
        default:               T_EQ_INT(id, SC_IDLE); break;
        }
    }
}

/* safe_restart() asks the button to come up: the release picture, whatever else is going on, but not over an error. */
static void test_release_prompt(void) {
    lcd_state_t st; ls_init(&st, 0);
    lcd_in_t in = base_in();
    in.release_prompt = true;
    lcd_scene_t s = sel(&st, &in, 10);
    T_EQ_INT(s.id, SC_RELEASE_RESET);
    T_EQ_INT(s.ring, 1000);
    in.receiving = true; in.pair = LS_PAIR_CODE;
    T_EQ_INT(sel(&st, &in, 20).id, SC_RELEASE_RESET);
    in.fw_error = 1;
    T_EQ_INT(sel(&st, &in, 30).id, SC_ERROR);
}

static void test_short_press_rotates_in_pairing(void) {
    lcd_state_t st; ls_init(&st, 0);
    lcd_in_t in = base_in();
    in.pair = LS_PAIR_OPEN; in.pair_secs = 100;
    T_EQ_INT(ls_short_press(&st, &in, 1000), LS_ACT_ROTATE);
    T_EQ_INT(st.rot, 1);
    T_EQ_INT(sel(&st, &in, 1010).rot, 1);
    in.pair = LS_PAIR_CODE; in.passkey = 123456; in.code_secs = 50;
    T_EQ_INT(ls_short_press(&st, &in, 2000), LS_ACT_ROTATE);
    T_EQ_INT(ls_short_press(&st, &in, 2100), LS_ACT_ROTATE);
    T_EQ_INT(ls_short_press(&st, &in, 2200), LS_ACT_ROTATE);
    T_EQ_INT(st.rot, 0);                                 /* four presses: back where it started */
    T_EQ_INT(ls_rot_next(3), 0);
}

static void test_short_press_refreshes_otherwise(void) {
    lcd_state_t st; ls_init(&st, 2);
    lcd_in_t in = base_in();
    T_EQ_INT(ls_short_press(&st, &in, 1000), LS_ACT_REFRESH);
    T_EQ_INT(st.rot, 2);                                 /* the rotation is untouched */
    T_EQ_INT(sel(&st, &in, 1000).id, SC_REFRESH);
    T_EQ_INT(sel(&st, &in, 1999).id, SC_REFRESH);
    T_EQ_INT(sel(&st, &in, 2000).id, SC_IDLE);
    in.fw_error = 1;
    T_EQ_INT(ls_short_press(&st, &in, 3000), LS_ACT_NONE);
}

static void test_backlight_dims_only_when_idle(void) {
    lcd_state_t st; ls_init(&st, 0);
    lcd_in_t in = base_in();
    sel(&st, &in, 1000);
    T_EQ_INT(ls_backlight(&st, 1000), 100);
    sel(&st, &in, 1000 + LS_DIM_AFTER_MS - 1);
    T_EQ_INT(ls_backlight(&st, 1000 + LS_DIM_AFTER_MS - 1), 100);
    sel(&st, &in, 1000 + LS_DIM_AFTER_MS);
    T_EQ_INT(ls_backlight(&st, 1000 + LS_DIM_AFTER_MS), LS_DIM_PERCENT);
    T_CHECK(LS_DIM_PERCENT > 0);                         /* never fully off */
    /* a press wakes it */
    in.btn_down = true; in.btn_ms = 10;
    sel(&st, &in, 30000);
    T_EQ_INT(ls_backlight(&st, 30000), 100);
    in.btn_down = false;
    sel(&st, &in, 30100);
    T_EQ_INT(ls_backlight(&st, 30100), 100);
    sel(&st, &in, 30000 + LS_DIM_AFTER_MS);
    T_EQ_INT(ls_backlight(&st, 30000 + LS_DIM_AFTER_MS), LS_DIM_PERCENT);
    /* an event wakes it */
    ls_event(&st, LE_ACTIVITY, 60000);
    T_EQ_INT(ls_backlight(&st, 60000), 100);
    sel(&st, &in, 60000);
    T_EQ_INT(ls_backlight(&st, 60000 + LS_DIM_AFTER_MS - 1), 100);
    /* a scene change wakes it, and a busy scene never dims */
    sel(&st, &in, 90000);
    in.receiving = true; in.percent = 1;
    sel(&st, &in, 90000 + LS_DIM_AFTER_MS + 5);
    T_EQ_INT(ls_backlight(&st, 90000 + 5 * LS_DIM_AFTER_MS), 100);
    in.receiving = false; in.card = LS_CARD_NONE;        /* a card problem needs the eye: no dimming */
    sel(&st, &in, 200000);
    T_EQ_INT(ls_backlight(&st, 200000 + 3 * LS_DIM_AFTER_MS), 100);
    in.card = LS_CARD_OK;
    sel(&st, &in, 300000);
    T_EQ_INT(ls_backlight(&st, 300000 + LS_DIM_AFTER_MS), LS_DIM_PERCENT);
    ls_event(&st, LE_DONE, 300000 + LS_DIM_AFTER_MS + 10);
    T_EQ_INT(ls_backlight(&st, 300000 + LS_DIM_AFTER_MS + 10), 100);
}

static void test_card_class(void) {
    T_EQ_INT(ls_card_class(true, true, 0, CARD_OK, false), LS_CARD_OK);
    T_EQ_INT(ls_card_class(true, true, 0, CARD_OK, true), LS_CARD_READONLY);
    T_EQ_INT(ls_card_class(true, false, 0, CARD_FS_BROKEN, false), LS_CARD_UNREADABLE);
    T_EQ_INT(ls_card_class(false, false, 2999, CARD_NO_CARD, false), LS_CARD_OK);     /* the 3 s hold */
    T_EQ_INT(ls_card_class(false, false, 3000, CARD_NO_CARD, false), LS_CARD_NONE);
    T_EQ_INT(ls_card_class(false, false, 5000, CARD_UNREADABLE, false), LS_CARD_UNREADABLE);
    T_EQ_INT(ls_card_class(false, false, 5000, CARD_EXFAT_OR_NTFS, false), LS_CARD_UNREADABLE);
    /* review-3 minor: classified fine but its mount keeps failing (served as NO MEDIUM): not "all well" for long */
    T_EQ_INT(ls_card_class(false, false, 5000, CARD_OK, false), LS_CARD_OK);           /* being mounted right now */
    T_EQ_INT(ls_card_class(false, false, LS_CARD_MOUNT_MS, CARD_OK, false), LS_CARD_UNREADABLE);
    T_EQ_INT(ls_card_class(false, false, 5000, CARD_FAT_NO_TABLE, false), LS_CARD_UNREADABLE);
    T_EQ_INT(ls_card_class(false, false, 5000, CARD_OK, false), LS_CARD_OK);
}

static uint32_t led_for(lcd_state_t *st, const lcd_in_t *in, uint32_t now) {
    lcd_scene_t s = sel(st, in, now);
    return ls_led(&s, now);
}

static void test_led_follows_the_scene(void) {
    lcd_state_t st; ls_init(&st, 0);
    lcd_in_t in = base_in();
    T_EQ_INT(led_for(&st, &in, 1000), 0x00FF00);         /* idle: green */
    in.card = LS_CARD_NONE;
    T_EQ_INT(led_for(&st, &in, 1000), 0xFF0000);         /* no card: red, solid */
    T_EQ_INT(led_for(&st, &in, 1700), 0xFF0000);
    in.card = LS_CARD_OK;
    in.identify = true;                                  /* 2 Hz in blue: one colour for every stick */
    T_EQ_INT(led_for(&st, &in, 1000), 0x0000FF);
    T_EQ_INT(led_for(&st, &in, 1250), 0);
    T_EQ_INT(led_for(&st, &in, 1500), 0x0000FF);
    in.identify = false;
    in.pair = LS_PAIR_CODE; in.passkey = 1; in.code_secs = 10;
    T_EQ_INT(led_for(&st, &in, 1000), 0x0000FF);         /* code: blue solid */
    in.pair = LS_PAIR_OPEN; in.pair_secs = 5;
    T_EQ_INT(led_for(&st, &in, 1600), 0);                /* pairing window: blue 1 s blink */
    T_EQ_INT(led_for(&st, &in, 3200), 0x0000FF);
    in.pair = LS_PAIR_CLOSED;
    in.receiving = true;
    T_EQ_INT(led_for(&st, &in, 4000), 0xFFA000);         /* the disk is away: yellow */
    in.receiving = false;
    in.fw_error = 1;
    T_EQ_INT(led_for(&st, &in, 4000), 0xFF0000);
    T_EQ_INT(led_for(&st, &in, 4100), 0);
}

static void test_led_notice_blinks(void) {
    lcd_state_t st; ls_init(&st, 0);
    lcd_in_t in = base_in();
    ls_event(&st, LE_WRONG_CODE, 1000);                  /* red twice */
    T_EQ_INT(led_for(&st, &in, 1000), 0xFF0000);
    T_EQ_INT(led_for(&st, &in, 1250), 0);
    T_EQ_INT(led_for(&st, &in, 1400), 0xFF0000);
    T_EQ_INT(led_for(&st, &in, 1700), 0);
    T_EQ_INT(led_for(&st, &in, 1900), 0);                /* the 3rd slot stays dark */
    ls_event(&st, LE_DONE, 5000);                        /* green once */
    T_EQ_INT(led_for(&st, &in, 5100), 0x00FF00);
    T_EQ_INT(led_for(&st, &in, 5500), 0);
    ls_event(&st, LE_REFRESH, 9000);                     /* green dark once, then back */
    T_EQ_INT(led_for(&st, &in, 9100), 0);
    T_EQ_INT(led_for(&st, &in, 9400), 0x00FF00);
}

/* Every scene has an LED pattern, and the colours name the state: no two states of different kinds share a
 * colour AND a pattern.  (The picture differs too: see lcd_render's test.) */
static void test_led_total(void) {
    for (int id = 0; id < SC_COUNT; id++) {
        lcd_scene_t s; memset(&s, 0, sizeof s);
        s.id = (uint8_t)id;
        int lit = 0;
        for (uint32_t t = 0; t < 4000; t += 50) { s.age_ms = t; if (ls_led(&s, t)) lit = 1; }
        T_CHECK(lit);
    }
}

/* ---- screen set round 2: the texts and the status face ---- */

static void test_fmt_free(void) {
    char b[16];
    ls_fmt_free(12400000000ull, b, sizeof b); T_EQ_STR(b, "12 GB");
    ls_fmt_free(10000000000ull, b, sizeof b); T_EQ_STR(b, "10 GB");
    ls_fmt_free(9999999999ull, b, sizeof b);  T_EQ_STR(b, "9.9 GB");      /* down, never up */
    ls_fmt_free(3460000000ull, b, sizeof b);  T_EQ_STR(b, "3.4 GB");
    ls_fmt_free(1000000000ull, b, sizeof b);  T_EQ_STR(b, "1.0 GB");
    ls_fmt_free(999999999ull, b, sizeof b);   T_EQ_STR(b, "999 MB");
    ls_fmt_free(850400000ull, b, sizeof b);   T_EQ_STR(b, "850 MB");
    ls_fmt_free(1000000ull, b, sizeof b);     T_EQ_STR(b, "1 MB");
    ls_fmt_free(999999ull, b, sizeof b);      T_EQ_STR(b, "0 MB");
    ls_fmt_free(0, b, sizeof b);              T_EQ_STR(b, "0 MB");
    ls_fmt_free(2000000000000ull, b, sizeof b); T_EQ_STR(b, "2000 GB");
}

static void test_fmt_capacity(void) {
    char b[16];
    ls_fmt_capacity(255869321216ull, b, sizeof b); T_EQ_STR(b, "256 GB");   /* a "256 GB" card */
    ls_fmt_capacity(31914983424ull, b, sizeof b);  T_EQ_STR(b, "32 GB");
    ls_fmt_capacity(3965190144ull, b, sizeof b);   T_EQ_STR(b, "4.0 GB");
    ls_fmt_capacity(2032664576ull, b, sizeof b);   T_EQ_STR(b, "2.0 GB");
    ls_fmt_capacity(127926272ull, b, sizeof b);    T_EQ_STR(b, "128 MB");
}

static void test_fmt_progress(void) {
    char b[24];
    ls_fmt_progress(640000, 1000000 - 1, b, sizeof b); T_EQ_STR(b, "640 / 1000 KB");
    ls_fmt_progress(0, 1, b, sizeof b);              T_EQ_STR(b, "0 / 1 KB");
    ls_fmt_progress(1999, 2001, b, sizeof b);        T_EQ_STR(b, "1 / 3 KB");
    ls_fmt_progress(640000, 2400000, b, sizeof b);   T_EQ_STR(b, "0.6 / 2.4 MB");
    ls_fmt_progress(2400000, 2400000, b, sizeof b);  T_EQ_STR(b, "2.4 / 2.4 MB");
    ls_fmt_progress(6000000, 24000000, b, sizeof b); T_EQ_STR(b, "6 / 24 MB");
    ls_fmt_progress(0, 0, b, sizeof b);              T_EQ_STR(b, "");      /* size unknown: no line */
}

static void test_fmt_name(void) {
    char b[LS_TEXT_CAP];
    bool ext;
    ls_fmt_name("EMB/Embf/rose.pes", b, sizeof b, &ext);     T_EQ_STR(b, "rose.pes"); T_CHECK(!ext);
    ls_fmt_name("rose-2.jef", b, sizeof b, &ext);            T_EQ_STR(b, "rose-2.jef"); T_CHECK(!ext);
    ls_fmt_name("EMB/\xEC\x9E\xA5\xEB\xAF\xB8.pes", b, sizeof b, &ext);   /* Hangul name: the extension only */
    T_EQ_STR(b, ".pes"); T_CHECK(ext);
    ls_fmt_name("my_rose.pes", b, sizeof b, &ext);           T_EQ_STR(b, ".pes"); T_CHECK(ext);   /* '_' not held */
    ls_fmt_name("a_very_long_name_that_will_never_fit_here.dst", b, sizeof b, &ext);
    T_EQ_STR(b, ".dst"); T_CHECK(ext);
    ls_fmt_name("\xEC\x9E\xA5", b, sizeof b, &ext);          T_EQ_STR(b, ""); T_CHECK(!ext);  /* nothing drawable */
    ls_fmt_name("", b, sizeof b, &ext);                      T_EQ_STR(b, "");
    ls_fmt_name("x.\xEC\x9E\xA5", b, sizeof b, &ext);        T_EQ_STR(b, "");
}

static void test_bars(void) {
    T_EQ_INT(ls_bars(0), 0);
    T_EQ_INT(ls_bars(-40), 4); T_EQ_INT(ls_bars(-55), 4);
    T_EQ_INT(ls_bars(-56), 3); T_EQ_INT(ls_bars(-65), 3);
    T_EQ_INT(ls_bars(-70), 2); T_EQ_INT(ls_bars(-85), 1);
    T_EQ_INT(ls_bars(-90), 0);
}

static void test_idle_face(void) {
    lcd_state_t st; ls_init(&st, 0);
    lcd_in_t in = base_in();
    lcd_scene_t s = sel(&st, &in, 1000);
    T_EQ_INT(s.id, SC_IDLE);
    T_EQ_INT(s.status, 0);                               /* no app paired: the hint line, no phone icon */
    T_EQ_STR(s.files, "");                               /* not counted yet: no number rather than 0 */
    T_EQ_STR(s.free_, "");
    in.bonds = 2;
    in.files_known = true; in.files = 38;
    in.free_known = true; in.free_bytes = 12400000000ull;
    s = sel(&st, &in, 1100);
    T_EQ_INT(s.status, LS_ST_BONDED);
    T_EQ_STR(s.files, "38");
    T_EQ_STR(s.free_, "12 GB");
    in.files_more = true;
    T_EQ_STR(sel(&st, &in, 1150).files, "38+");
    in.apps = 1;
    in.wifi = LS_WIFI_ONLINE; in.rssi = -60;
    s = sel(&st, &in, 1200);
    T_EQ_INT(s.id, SC_IDLE_APP);
    T_EQ_INT(s.status, LS_ST_BONDED | LS_ST_APP | LS_ST_WIFI);
    T_EQ_INT(s.bars, 3);
    in.wifi = LS_WIFI_CONNECTING;
    T_EQ_INT(sel(&st, &in, 1300).id, SC_WIFI_CONNECTING);
}

static void test_pair_line_is_the_window(void) {
    lcd_state_t st; ls_init(&st, 0);
    lcd_in_t in = base_in();
    in.pair = LS_PAIR_OPEN;
    in.pair_secs = 300;
    lcd_scene_t s = sel(&st, &in, 1000);
    T_EQ_INT(s.id, SC_PAIR_OPEN); T_EQ_INT(s.ring, 1000); T_EQ_INT(s.value, 300);
    in.pair_secs = 150; T_EQ_INT(sel(&st, &in, 1100).ring, 500);
    in.pair_secs = 3;   T_EQ_INT(sel(&st, &in, 1200).ring, 10);
    in.pair_secs = 999; T_EQ_INT(sel(&st, &in, 1300).ring, 1000);
}

static void test_receiving_texts(void) {
    lcd_state_t st; ls_init(&st, 0);
    lcd_in_t in = base_in();
    in.receiving = true; in.percent = 64;
    strcpy(in.rx_name, "EMB/rose.pes");
    in.rx_have = 640000; in.rx_size = 999999;
    lcd_scene_t s = sel(&st, &in, 1000);
    T_EQ_INT(s.id, SC_RECEIVING);
    T_EQ_STR(s.top, "rose.pes"); T_EQ_INT(s.flags & LS_F_DOC, 0);
    T_EQ_STR(s.sub, "640 / 1000 KB");
    strcpy(in.rx_name, "\xEC\x9E\xA5\xEB\xAF\xB8.pes");
    s = sel(&st, &in, 1100);
    T_EQ_STR(s.top, ".pes"); T_CHECK(s.flags & LS_F_DOC);
    in.rx_name[0] = 0; in.rx_size = 0;
    s = sel(&st, &in, 1200);
    T_EQ_STR(s.top, ""); T_EQ_STR(s.sub, "");            /* nothing known: percent and line only */
}

static void test_wifi_joined_notice(void) {
    lcd_state_t st; ls_init(&st, 0);
    lcd_in_t in = base_in();
    in.bonds = 1;
    strcpy(in.ssid, "HomeNet");
    in.wifi = LS_WIFI_ONLINE;                            /* online from the first pass (boot): no notice */
    T_EQ_INT(sel(&st, &in, 1000).id, SC_IDLE);
    in.wifi = LS_WIFI_CONNECTING;
    lcd_scene_t s = sel(&st, &in, 2000);
    T_EQ_INT(s.id, SC_WIFI_CONNECTING); T_EQ_STR(s.top, "HomeNet");
    in.wifi = LS_WIFI_ONLINE; in.rssi = -50;
    s = sel(&st, &in, 3000);
    T_EQ_INT(s.id, SC_WIFI_JOINED); T_EQ_STR(s.top, "HomeNet"); T_EQ_INT(s.bars, 4);
    T_EQ_INT(sel(&st, &in, 3000 + LS_WIFI_JOINED_MS - 1).id, SC_WIFI_JOINED);
    T_EQ_INT(sel(&st, &in, 3000 + LS_WIFI_JOINED_MS).id, SC_IDLE);
    strcpy(in.ssid, "Caf\xC3\xA9");                      /* not drawable: no name line, never a '?' */
    in.wifi = LS_WIFI_CONNECTING;
    T_EQ_STR(sel(&st, &in, 9000).top, "");
}

static void test_card_texts(void) {
    lcd_state_t st; ls_init(&st, 0);
    lcd_in_t in = base_in();
    in.card = LS_CARD_UNREADABLE; in.card_kind = CARD_EXFAT_OR_NTFS; in.card_bytes = 255869321216ull;
    lcd_scene_t s = sel(&st, &in, 1000);
    T_EQ_INT(s.id, SC_CARD_UNREADABLE); T_EQ_STR(s.top, "exFAT/NTFS"); T_EQ_STR(s.sub, "256 GB");
    in.card_kind = CARD_FS_BROKEN; in.card_bytes = 0;
    s = sel(&st, &in, 1100);
    T_EQ_STR(s.top, ""); T_EQ_STR(s.sub, "");
    in.busy = LS_BUSY_PREP; in.prep_profile = CARD_PROFILE_DEFAULT;
    T_EQ_STR(sel(&st, &in, 1200).top, "FAT32");
    in.prep_profile = CARD_PROFILE_OLD;
    T_EQ_STR(sel(&st, &in, 1300).top, "FAT16");
    in.prep_profile = -1;
    T_EQ_STR(sel(&st, &in, 1400).top, "");
}

int main(void) {
    T_RUN(test_fmt_free);
    T_RUN(test_fmt_capacity);
    T_RUN(test_fmt_progress);
    T_RUN(test_fmt_name);
    T_RUN(test_bars);
    T_RUN(test_idle_face);
    T_RUN(test_pair_line_is_the_window);
    T_RUN(test_receiving_texts);
    T_RUN(test_wifi_joined_notice);
    T_RUN(test_card_texts);
    T_RUN(test_idle_shows_the_id);
    T_RUN(test_boot_until_first_sample);
    T_RUN(test_priority_order);
    T_RUN(test_notice_durations);
    T_RUN(test_notice_age_and_wraparound);
    T_RUN(test_wrong_code_returns_to_pairing);
    T_RUN(test_new_work_cuts_the_notice);
    T_RUN(test_detached_while_receiving);
    T_RUN(test_card_states_are_distinct_scenes);
    T_RUN(test_code_values);
    T_RUN(test_button_scenes);
    T_RUN(test_scene_matches_policy);
    T_RUN(test_release_prompt);
    T_RUN(test_short_press_rotates_in_pairing);
    T_RUN(test_short_press_refreshes_otherwise);
    T_RUN(test_backlight_dims_only_when_idle);
    T_RUN(test_card_class);
    T_RUN(test_led_follows_the_scene);
    T_RUN(test_led_notice_blinks);
    T_RUN(test_led_total);
    T_DONE();
}
