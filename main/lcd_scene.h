/*
 * lcd_scene.h - what the 160x80 panel and the LED say, as pure data and pure decisions.
 *
 * Pure C, libc only: no ESP-IDF includes, so it compiles and is tested on the host (test_lcd_scene.c).  A scene is
 * an id plus a few values (the stick ID, the connection code, a number, a time, a progress, an error number) and a
 * few short ASCII texts this module formats (screen set round 2, owner 2026-12-20: the product name, free space,
 * file count, an ASCII file or Wi-Fi name; never a sentence, never a non-ASCII name).  The ID is drawn in one colour
 * on every stick.  lcd_render.c draws a scene into a framebuffer, lcd_ui.c owns the panel and the LED and calls this
 * module; nothing else decides what is on the glass or which colour the LED is.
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
    SC_IDLE,             /* the status face: name + status icons, the ID, the card line (or, with no app paired,
                          * the "hold 2s -> Bluetooth" hint) */
    SC_IDLE_APP,         /* the same with an app connected (the phone icon lit) */
    SC_PAIR_OPEN,        /* Bluetooth rune + "HoopLoop Stick", the ID, the time left as the bottom line */
    SC_CODE,             /* lock + "HoopLoop Stick <ID>" + the 6-digit code (3+3) + a 60 s line */
    SC_WRONG_CODE,       /* lock + cross, 1.5 s */
    SC_CONNECTED,        /* phone + check, 1.5 s */
    SC_RECEIVING,        /* the disk is away: file name, percent, bytes so far / size, the progress line */
    SC_BUSY_DISK,        /* the disk is away: delete / move: card + dots */
    SC_PREPARING,        /* the disk is away: card preparation (format): card + the format + dots */
    SC_DONE,             /* check, 1.2 s */
    SC_FAILED,           /* cross in a ring, 2 s */
    SC_NO_CARD,          /* card crossed out */
    SC_CARD_UNREADABLE,  /* card + '?' + what it holds (exFAT/NTFS) and its size, when known */
    SC_CARD_READONLY,    /* card + lock */
    SC_WIFI_CONNECTING,  /* the network's name (ASCII) + Wi-Fi waves, filling */
    SC_WIFI_FAILED,      /* Wi-Fi + cross, 2 s */
    SC_IDENTIFY,         /* screen in the accent blue with the ID, blinking at 2 Hz */
    SC_REFRESH,          /* circular arrow, 1 s (short press: re-present the disk) */
    SC_HOLD_PAIR,        /* blue ring filling from 1 s to 2 s of holding */
    SC_HOLD_RESET,       /* red ring + seconds left, 8 s to 15 s of holding */
    SC_RELEASE_RESET,    /* full red ring + finger-release icon: let go to reset; the ring drains for 5 s */
    SC_ERROR,            /* warning triangle + a number */
    SC_WIFI_JOINED,      /* the network's name + signal bars, Wi-Fi waves + check, 1.5 s */
    SC_COUNT
} lcd_scene_id_t;

/* Seconds of the pairing window (pairing.h PAIR_WINDOW_MS): the bottom line of SC_PAIR_OPEN is pair_secs of these. */
#define LS_PAIR_WINDOW_S 300u
#define LS_TEXT_CAP 24        /* a scene text: one line of the glass */
#define LS_NAME_CAP 48        /* a received file name as it comes in (trimmed to the last path part) */

/* lcd_scene_t.status bits: what the idle face's icons say. */
#define LS_ST_BONDED 0x01u   /* at least one app is paired (else: the hint line, no phone icon) */
#define LS_ST_APP    0x02u   /* an app is connected now (phone icon lit) */
#define LS_ST_WIFI   0x04u   /* Wi-Fi is online (signal bars) */
/* lcd_scene_t.flags */
#define LS_F_DOC     0x01u   /* SC_RECEIVING: top is only the file's extension (its name has characters the font
                              * does not hold): draw a file icon before it */

typedef enum { LS_PAIR_CLOSED = 0, LS_PAIR_OPEN, LS_PAIR_CODE } ls_pair_t;
typedef enum { LS_BUSY_NONE = 0, LS_BUSY_DISK, LS_BUSY_PREP } ls_busy_t;
typedef enum { LS_CARD_OK = 0, LS_CARD_NONE, LS_CARD_UNREADABLE, LS_CARD_READONLY } ls_card_t;
typedef enum { LS_WIFI_OFF = 0, LS_WIFI_CONNECTING, LS_WIFI_ONLINE } ls_wifi_t;

/* Error numbers shown by SC_ERROR (digits only; 1..99). */
#define LS_ERR_USB 1     /* USB start failed: the stick cannot present a disk */

/* What is true now.  Zero-initialised means "nothing special": idle. */
typedef struct {
    char     id[5];          /* the 4-character stick ID ("" until known) */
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
    /* screen set round 2: what the richer screens show.  Each has an "unknown" value that shows nothing. */
    uint8_t  bonds;          /* paired apps (the bond table); 0 = none: the idle face shows the hint line */
    int8_t   rssi;           /* dBm of the Wi-Fi link while online; 0 = unknown */
    char     ssid[33];       /* the network's name as stored (any bytes); shown only when the font holds every one */
    bool     files_known;    /* the refresh task has counted the volume ... */
    bool     files_more;     /* ... (the walk stopped early or a folder was not read: "n+") ... */
    uint32_t files;          /* ... and found this many files */
    bool     free_known;     /* FatFs knows the free space (FSINFO or its last count) ... */
    uint64_t free_bytes;     /* ... this much */
    char     rx_name[LS_NAME_CAP];  /* the file being received: its path or name as sent (any bytes), "" unknown */
    uint32_t rx_have, rx_size;      /* bytes received so far / announced size (rx_size 0 = unknown) */
    uint8_t  card_kind;      /* CARD_* classification of a card with no usable volume (card_layout.h) */
    uint64_t card_bytes;     /* the card's capacity, 0 = unknown */
    int8_t   prep_profile;   /* the format being written: CARD_PROFILE_* (0 FAT32, 1 FAT16), -1 = unknown */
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
    LE_WIFI_JOINED,     /* Wi-Fi went from connecting to online (ls_select raises it itself from the wifi input) */
} lcd_event_t;

#define LS_DONE_MS        1200u
#define LS_FAILED_MS      2000u
#define LS_WRONG_CODE_MS  1500u
#define LS_CONNECTED_MS   1500u
#define LS_REFRESH_MS     1000u
#define LS_WIFI_FAILED_MS 2000u
#define LS_WIFI_JOINED_MS 1500u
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
    uint8_t  status;         /* LS_ST_* (SC_IDLE, SC_IDLE_APP) */
    uint8_t  bars;           /* Wi-Fi signal 0..4 (SC_IDLE*, SC_WIFI_JOINED) */
    uint8_t  flags;          /* LS_F_* */
    uint32_t value;          /* SC_CODE: the code; SC_PAIR_OPEN: seconds left; SC_RECEIVING: percent;
                              * SC_HOLD_RESET: seconds left; SC_ERROR: the number */
    uint16_t ring;           /* 0..1000: ring / bar progress (SC_HOLD_*, SC_RELEASE_RESET, SC_CODE, SC_RECEIVING,
                              * SC_PAIR_OPEN: share of the window left) */
    uint8_t  anim;           /* animation step for the scenes that move; 0 for the others */
    uint32_t age_ms;         /* how long the notice has been up (the LED pattern counts its blinks from it) */
    /* Texts, formatted here, drawn as they are ("" = draw nothing).  Every byte is one the font holds. */
    char     top[LS_TEXT_CAP];    /* SC_RECEIVING: file name or ".ext"; SC_WIFI_*: network name;
                                   * SC_CARD_UNREADABLE: "exFAT/NTFS"; SC_PREPARING: "FAT32" / "FAT16" */
    char     sub[LS_TEXT_CAP];    /* SC_RECEIVING: "640 / 1000 KB"; SC_CARD_UNREADABLE: the card's size */
    char     files[8];            /* SC_IDLE*: the file count, "38" or "5000+" */
    char     free_[12];           /* SC_IDLE*: the free space, "12 GB" */
} lcd_scene_t;

/* The selector's memory: the single active notice, the rotation and the dimming clock. */
typedef struct {
    uint8_t  rot;
    uint8_t  notice;         /* lcd_event_t of the active notice, 0 = none */
    uint32_t notice_start, notice_until;
    uint8_t  last_id;
    uint32_t quiet_since;    /* when the stick last had something to say (a scene change, a press, an event) */
    bool     quiet_valid;
    uint8_t  last_wifi;      /* ls_wifi_t of the last pass: connecting -> online raises LE_WIFI_JOINED */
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

/* ---- the texts (pure; test_lcd_scene.c pins the rules) ---- */

/* Free space, decimal units (1 GB = 10^9 bytes, as cards are sold), rounded DOWN so it never promises more than
 * there is: >= 10 GB "12 GB"; >= 1 GB "3.4 GB"; >= 1 MB "850 MB"; below "0 MB". */
void ls_fmt_free(uint64_t bytes, char *out, size_t cap);
/* A card's capacity, the same units rounded to the NEAREST (a "256 GB" card holds 255.9 * 10^9 bytes). */
void ls_fmt_capacity(uint64_t bytes, char *out, size_t cap);
/* Received / size: under 1 MB in KB ("640 / 1000 KB"), under 10 MB in MB with one decimal ("0.6 / 2.4 MB"), else
 * whole MB.  So far rounds down, the size up (a 1-byte file is "0 / 1 KB"). */
void ls_fmt_progress(uint32_t have, uint32_t size, char *out, size_t cap);
/* A name for the glass: the part after the last '/', copied when the font holds every byte (and it fits cap).
 * Otherwise its extension (".pes", returned with *ext_only set) when that is drawable, else "". */
void ls_fmt_name(const char *in, char *out, size_t cap, bool *ext_only);
/* Signal bars from dBm: >= -55 four, >= -65 three, >= -75 two, >= -85 one, else none; 0 dBm (unknown) none. */
uint8_t ls_bars(int rssi);
