/*
 * lcd_render.h - draws a scene (lcd_scene.h) into RGB565 pixels.  Pure C, libc + libm: the firmware's lcd.c only
 * blits what this produces, and tools/lcd-preview renders the very same code on the host.
 *
 * The panel is 160x80 (LCD_PANEL_W x LCD_PANEL_H).  The picture is drawn in the scene's own orientation: landscape
 * 160x80 for rot 0 and 2, portrait 80x160 for rot 1 and 3 (quarter turns clockwise; rot 2 is the landscape
 * picture upside down), then mapped onto the 160x80 panel pixels.  A caller with no frame buffer (the board has no
 * PSRAM) asks for a band of panel rows at a time.
 */
#pragma once

#include <stdint.h>

#include "lcd_scene.h"

#define LCD_PANEL_W 160
#define LCD_PANEL_H 80

/* Renders panel rows [row0, row0 + rows) of the scene into buf (rows * LCD_PANEL_W pixels, row-major, RGB565 in
 * host byte order; the panel driver swaps bytes).  now_ms is the clock the animations read.  Rows outside the
 * panel are ignored.  The whole picture is deterministic: same scene + same now = same pixels. */
void lcd_render_band(const lcd_scene_t *s, uint32_t now_ms, uint16_t *buf, int row0, int rows);

/* Whether two scenes would look different on the glass: true when a redraw is needed. */
int lcd_render_differs(const lcd_scene_t *a, const lcd_scene_t *b);

/* RGB888 -> RGB565. */
uint16_t lcd_rgb565(uint32_t rgb);

/* Where SC_CODE puts its parts, in the scene's own (logical) canvas: the padlock, the two 3-digit groups (ink
 * boxes of the digits as drawn) and the 60 s bar.  The renderer draws from these very boxes; test_lcd_render.c
 * checks that the padlock stays clear of the digits. */
typedef struct { int x, y, w, h; } lcd_box_t;
typedef struct { lcd_box_t lock, name, grp[2], bar; } lcd_code_layout_t;   /* name: the top line beside the lock */
void lcd_code_layout(const lcd_scene_t *s, lcd_code_layout_t *out);
