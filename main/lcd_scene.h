/*
 * lcd_scene.h - what the 160x80 panel and the LED say, as pure data and pure decisions.
 *
 * Pure C, libc only: no ESP-IDF includes, so it compiles and is tested on the host (test_lcd_scene.c).  The LCD has
 * no words (owner, 2026-12-17): a scene is an id plus a few values (the stick ID, the connection code, a number, a
 * time, a progress, an error number).  lcd_render.c draws a scene into a framebuffer, lcd_ui.c owns the panel and the
 * LED and calls this module; nothing else decides what is on the glass or which colour the LED is.
 *
 * Inputs come as LEVELS (lcd_in_t: what is true now) and as EVENTS (lcd_event_t: something just happened and a
 * notice must show for a while).  ls_select() turns both into exactly one scene by a fixed priority; the LED pattern
 * is a function of that scene, so the LCD and the LED can never disagree.
 *
 * Priority, highest first (docs/app-link/design.md, "The LCD"):
 *   1 firmware error            2 button held / release prompt / refresh notice   3 boot logo     4 identify
 *   5 connection code           6 wrong code / connected notice  7 disk away (receiving, delete/move, preparing)
 *   8 done / failed notice      9 pairing window open           10 Wi-Fi connecting / failed
 *   11 card problem            12 idle (the ID)
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    SC_BOOT = 0,         /* logo placeholder + three dots, until the first sample */
    SC_IDLE,             /* the 4-character ID in the stick's colour */
    SC_IDLE_APP,         /* the same with a phone badge: an app is connected */
    SC_PAIR_OPEN,        /* radio waves + m:ss left in the 5-minute window */
    SC_CODE,             /* lock + the 6-digit code (3+3) + a 60 s line */
    SC_WRONG_CODE,       /* lock + cross, 1.5 s */
    SC_CONNECTED,        /* phone + check, 1.5 s */
    SC_RECEIVING,        /* the disk is away: card + arrow + percent + bar */
    SC_BUSY_DISK,        /* the disk is away: delete / move: card + dots */
    SC_PREPARING,        /* the disk is away: card preparation (format): card + warning triangle + dots */
    SC_DONE,             /* check, 1.2 s */
    SC_FAILED,           /* cross in a ring, 2 s */
    SC_NO_CARD,          /* card crossed out */
    SC_CARD_UNREADABLE,  /* card + '?': cannot be read or needs preparing (formatting) */
    SC_CARD_READONLY,    /* card + lock */
    SC_WIFI_CONNECTING,  /* Wi-Fi waves, filling */
    SC_WIFI_FAILED,      /* Wi-Fi + cross, 2 s */
    SC_IDENTIFY,         /* screen in the stick's colour with the ID, blinking at 2 Hz */
    SC_REFRESH,          /* circular arrow, 1 s (short press: re-present the disk) */
    SC_HOLD_PAIR,        /* blue ring filling from 1 s to 2 s of holding */
    SC_HOLD_RESET,       /* red ring + seconds left, 8 s to 15 s of holding */
    SC_RELEASE_RESET,    /* full red ring + finger-release icon: let go to reset; the ring drains for 5 s */
    SC_ERROR,            /* warning triangle + a number */
    SC_COUNT
} lcd_scene_id_t;

typedef enum { LS_PAIR_CLOSED = 0, LS_PAIR_OPEN, LS_PAIR_CODE } ls_pair_t;
typedef enum { LS_BUSY_NONE = 0, LS_BUSY_DISK, LS_BUSY_PREP } ls_busy_t;
typedef enum { LS_CARD_OK = 0, LS_CARD_NONE, LS_CARD_UNREADABLE, LS_CARD_READONLY } ls_card_t;
typedef enum { LS_WIFI_OFF = 0, LS_WIFI_CONNECTING, LS_WIFI_ONLINE } ls_wifi_t;

/* Error numbers shown by SC_ERROR (digits only; 1..99). */
#define LS_ERR_USB 1     /* USB start failed: the stick cannot present a disk */

/* What is true now.  Zero-initialised means "nothing special": idle. */
typedef struct {
    char     id[5];          /* the 4-character stick ID ("" until known) */
    uint32_t stick_rgb;      /* its colour, 0xRRGGBB */
    bool     booting;        /* before the first sample of the system */
    uint8_t  fw_error;       /* 0 = none, else the number to show */
    bool     btn_down;       /* the BOOT button is held ... */
    uint32_t btn_ms;         /* ... for this long */
    bool     release_prompt; /* safe_restart() is waiting for the button to come up before it restarts */
    bool     identify;       /* the app asked the stick to show itself */
    uint8_t  pair;           /* ls_pair_t */
    uint32_t pair_secs;      /* seconds left of the 5-minute window (LS_PAIR_OPEN) */
    uint32_t passkey;        /* 0..999999 (LS_PAIR_CODE) */
    uint8_t  code_secs;      /* seconds left of the code, 0..60 (LS_PAIR_CODE) */
    uint8_t  apps;           /* connected, authenticated app links */
    bool     receiving;      /* an app is sending a file: the disk is away */
    uint8_t  percent;        /* 0..100 of that transfer */
    uint8_t  busy;           /* ls_busy_t: another operation that takes the disk away */
    uint8_t  card;           /* ls_card_t */
    uint8_t  wifi;           /* ls_wifi_t */
} lcd_in_t;

/* Something just happened; show a notice for a fixed time. */
typedef enum {
    LE_DONE = 1,        /* a file arrived / an operation finished */
    LE_FAILED,          /* a transfer failed, was cut or cancelled */
    LE_WRONG_CODE,      /* the app typed a wrong connection code */
    LE_CONNECTED,       /* an app connected (pairing succeeded) */
    LE_REFRESH,         /* a short press re-presented the disk */
    LE_WIFI_FAILED,     /* joining Wi-Fi failed */
    LE_ACTIVITY,        /* nothing to show, but the backlight comes back to full */
} lcd_event_t;

#define LS_DONE_MS        1200u
#define LS_FAILED_MS      2000u
#define LS_WRONG_CODE_MS  1500u
#define LS_CONNECTED_MS   1500u
#define LS_REFRESH_MS     1000u
#define LS_WIFI_FAILED_MS 2000u
#define LS_CARD_HOLD_MS   3000u     /* a card missing for less than this shows nothing (a re-mount blip) */
/* A card classified fine but still not mounted after this shows as unreadable. Generous: a mount includes the
 * recovery and, on a big card whose FSINFO is invalid, a whole-FAT free count (refresh.c: ~32k sector reads on a
 * 128 GiB FAT32 card) before the volume is served. */
#define LS_CARD_MOUNT_MS 60000u
#define LS_DIM_AFTER_MS   20000u    /* idle this long: dim ... */
#define LS_DIM_PERCENT    20        /* ... to this backlight level (never off) */

/* The scene to draw: an id plus its values.  Everything the renderer and the LED need, nothing else. */
typedef struct {
    uint8_t  id;             /* lcd_scene_id_t */
    uint8_t  rot;            /* 0..3, quarter turns clockwise (0 and 2 landscape, 1 and 3 portrait) */
    char     stick[5];       /* the ID */
    uint32_t stick_rgb;
    bool     app_badge;      /* SC_IDLE_APP */
    uint32_t value;          /* SC_CODE: the code; SC_PAIR_OPEN: seconds left; SC_RECEIVING: percent;
                              * SC_HOLD_RESET: seconds left; SC_ERROR: the number */
    uint16_t ring;           /* 0..1000: ring / bar progress (SC_HOLD_*, SC_RELEASE_RESET, SC_CODE, SC_RECEIVING) */
    uint8_t  anim;           /* animation step for the scenes that move; 0 for the others */
    uint32_t age_ms;         /* how long the notice has been up (the LED pattern counts its blinks from it) */
} lcd_scene_t;

/* The selector's memory: the single active notice, the rotation and the dimming clock. */
typedef struct {
    uint8_t  rot;
    uint8_t  notice;         /* lcd_event_t of the active notice, 0 = none */
    uint32_t notice_start, notice_until;
    uint8_t  last_id;
    uint32_t quiet_since;    /* when the stick last had something to say (a scene change, a press, an event) */
    bool     quiet_valid;
} lcd_state_t;

void ls_init(lcd_state_t *st, uint8_t rot);

/* An event: starts (or replaces) the notice for it.  LE_ACTIVITY only wakes the backlight. */
void ls_event(lcd_state_t *st, lcd_event_t ev, uint32_t now);

/* The scene for these inputs at time now (ms, one monotonic clock; unsigned subtraction, wrap safe).  Expires
 * notices, drops a done/failed notice when new work starts, and keeps the dimming clock. */
lcd_scene_t ls_select(lcd_state_t *st, const lcd_in_t *in, uint32_t now);

/* A short press (released between BP_DEBOUNCE_MS and BP_REFRESH_MAX_MS): while the pairing window or the code is
 * shown the press turns the picture 90 degrees (LS_ACT_ROTATE: the caller saves st->rot); otherwise it asks for a
 * refresh of the disk (LS_ACT_REFRESH: the caller calls refresh_request) and starts the refresh notice. */
typedef enum { LS_ACT_NONE = 0, LS_ACT_REFRESH, LS_ACT_ROTATE } ls_action_t;
ls_action_t ls_short_press(lcd_state_t *st, const lcd_in_t *in, uint32_t now);

/* The LED, 0xRRGGBB (0 = dark), a function of the scene and the time only. */
uint32_t ls_led(const lcd_scene_t *s, uint32_t now);

/* The backlight level, LS_DIM_PERCENT..100: dims after LS_DIM_AFTER_MS in the idle scenes only; any event, press or
 * scene change brings it back.  Call after ls_select. */
int ls_backlight(const lcd_state_t *st, uint32_t now);

/* Card slot state -> LS_CARD_*: sd_ok / fs_ok as refresh_status() says, missing_ms how long sd_ok has been false,
 * card_state the CARD_* classification of the raw card (card_layout.h), read_only a card whose write-protect is set
 * (no detection exists yet: pass false).  A card missing for under LS_CARD_HOLD_MS reads as OK. */
uint8_t ls_card_class(bool sd_ok, bool fs_ok, uint32_t missing_ms, int card_state, bool read_only);

/* True for the scenes that show the stick is waiting for nothing (the dimming applies to these). */
bool ls_is_idle_scene(uint8_t id);

/* The 0..3 rotation after n more quarter turns. */
uint8_t ls_rot_next(uint8_t rot);
