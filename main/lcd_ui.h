/*
 * lcd_ui.h - the display and LED task: the one owner of every pixel on the panel and of the LED.
 *
 * Other tasks never draw and never call led_set().  They tell this module what is true (lcd_ui_set_*) or what just
 * happened (lcd_ui_event); the task turns that into one scene (lcd_scene.c, pure, host-tested), draws it
 * (lcd_render.c, pure) and sets the LED from the same scene, so the two can never disagree.  It samples the card
 * and Wi-Fi itself (cached, no NVS polling), never takes sdcard_lock except through the throttled card classifier,
 * and keeps working whatever the other tasks do.
 *
 * Everything here is safe from any task and never blocks (a short critical section copies a small struct).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "lcd_scene.h"

/* Creates the task (core 0, priority below the refresh task).  Call right after lcd_init() and led_init(), so the
 * boot logo is up while the SD card mounts.  Until lcd_ui_ready() the task does not touch refresh/net/applink. */
void lcd_ui_start(void);

/* Call once refresh_start(), net_start() and applink_start() have run: from here the task samples them and the boot
 * logo may give way to the first real scene. */
void lcd_ui_ready(void);

/* What the app link knows (applink.c pushes this about every 200 ms, or when it changes). */
typedef struct {
    uint8_t  pair;        /* ls_pair_t */
    uint32_t pair_secs;   /* seconds left in the 5-minute window */
    uint32_t passkey;     /* the connection code while pair == LS_PAIR_CODE */
    uint8_t  code_secs;   /* seconds left of that code (0..60) */
    bool     identify;
    uint8_t  apps;        /* connected, authenticated app links */
    bool     receiving;   /* a file is being received (the disk is away from the machine) */
    uint8_t  percent;
    uint8_t  bonds;       /* paired apps (the idle face and the "hold 2 s" hint read it) */
    char     rx_path[48]; /* while receiving: the file name as sent (UTF-8; lcd_scene.c shows it only if ASCII) */
    uint32_t rx_have, rx_size;
} lcd_link_t;
void lcd_ui_set_link(const lcd_link_t *l);

/* Another operation has the disk away from the machine: LS_BUSY_NONE, LS_BUSY_DISK (delete / move), LS_BUSY_PREP
 * (card preparation).  Set when it starts, cleared when it ends. */
void lcd_ui_set_busy(uint8_t busy);

/* A card that is mounted but write-protected (no detection exists yet; wire it when it does). */
void lcd_ui_set_card_read_only(bool read_only);

/* A firmware error number to show (1..99, LS_ERR_*), 0 clears it.  The scene stays up until cleared. */
void lcd_ui_set_error(uint8_t code);

/* A notice: done, failed, wrong code, connected, Wi-Fi failed.  LE_ACTIVITY only wakes the backlight. */
void lcd_ui_event(lcd_event_t ev);

/* The BOOT button state, called by the button task on every poll while it is down (held_ms since it went down) and
 * once with down = false when it comes up. */
void lcd_ui_button(bool down, uint32_t held_ms);

/* A short press: while the pairing or code picture is up it turns the picture 90 degrees and saves the rotation
 * (returns LS_ACT_ROTATE); otherwise it starts the refresh notice and returns LS_ACT_REFRESH, and the caller asks
 * the refresh task for a forced refresh. */
ls_action_t lcd_ui_short_press(void);

/* safe_restart() is waiting for the BOOT button to come up: show the release picture while true. */
void lcd_ui_set_release_prompt(bool on);
