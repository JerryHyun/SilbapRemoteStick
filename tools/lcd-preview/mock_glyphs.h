/* mock_glyphs.h - glyphs the screen proposals add, shared by lcd_screens.c (round 1) and lcd_screens_r2.c (round 2).
 * Include after main/lcd_render.c (it uses its static primitives).  Stroke weights as in lcd_render.c. */
#pragma once

#define C_ACC RGB(0x69, 0x8A, 0xC8)   /* the app's one blue */
#define C_DIM RGB(40, 40, 40)         /* the track under a line */
#define C_SOFT RGB(165, 168, 175)     /* secondary text: the name, units */

/* The Bluetooth rune, h tall, centred on (cx, cy). */
static inline void bt_rune(const cv_t *c, int cx, int cy, int h, int t, uint16_t col) {
    int top = cy - h / 2, bot = cy + h / 2, q = h / 4, x0 = cx - h / 8;
    thick_line(c, x0, top, x0, bot, t, col);
    thick_line(c, x0, top, x0 + q, cy - q, t, col);
    thick_line(c, x0 + q, cy - q, x0 - q, cy + q, t, col);
    thick_line(c, x0, bot, x0 + q, cy + q, t, col);
    thick_line(c, x0 + q, cy + q, x0 - q, cy - q, t, col);
}

/* A small SD card for the status strip: outline with the cut corner, w x h, top-left (x, y). */
static inline void card_s(const cv_t *c, int x, int y, int w, int h, uint16_t col) {
    int ch = w / 3;
    rect(c, x, y, 2, h, col);
    rect(c, x, y + h - 2, w, 2, col);
    rect(c, x + w - 2, y + ch, 2, h - ch, col);
    rect(c, x, y, w - ch, 2, col);
    thick_line(c, x + w - ch, y, x + w - 1, y + ch, 2, col);
}

/* A small Wi-Fi fan for the status strip: dot at the bottom centre (cx, by), three arcs. */
static inline void wifi_s(const cv_t *c, int cx, int by, uint16_t col) {
    disc(c, cx, by - 1, 1, col);
    for (int i = 0; i < 3; i++) {
        int ro = 4 + i * 4;
        sector(c, cx, by, ro, ro - 2, 360 - 45, 360 + 45, col);
    }
}

/* The time / progress line of the bottom zone: grey track, blue share (x, y, w given for portrait). */
static inline void line_at(const cv_t *c, int x, int y, int w, int perm, uint16_t col) {
    rect(c, x, y, w, 4, C_DIM);
    if (perm > 0) rect(c, x, y, w * (perm > 1000 ? 1000 : perm) / 1000, 4, col);
}
static inline void line_bottom(const cv_t *c, int perm, uint16_t col) { line_at(c, 8, 72, 144, perm, col); }

/* "Hold the button": the button (a dot) inside the blue ring that fills while it is held (SC_HOLD_PAIR's own ring),
 * drawn three quarters full. */
static inline void hold_glyph(const cv_t *c, int cx, int cy, int r, uint16_t col) {
    sector(c, cx, cy, r, r - 3, 0, 360, C_GREY);
    sector(c, cx, cy, r, r - 3, 0, 270, C_ACC);
    disc(c, cx, cy, r - 6, col);
}

/* A small phone for the status strip: outline with a thick chin (phone() reads as a box at this size). */
static inline void phone_s(const cv_t *c, int x, int y, int w, int h, uint16_t col) {
    rect(c, x, y, w, 2, col);
    rect(c, x, y, 2, h, col);
    rect(c, x + w - 2, y, 2, h, col);
    rect(c, x, y + h - 4, w, 4, col);
    rect(c, x + w / 2 - 1, y + h - 3, 2, 2, C_BLACK);
}

static inline void arrow_right(const cv_t *c, int x, int cy, int w, uint16_t col) {
    rect(c, x, cy - 1, w - 5, 3, col);
    tri_fill(c, x + w - 6, cy - 5, x + w - 6, cy + 5, x + w, cy, col);
}

/* Signal bars, 4 bars 2 px wide, bottom at by, left at x; lit = 0..4 (grey when not lit). 11 x 12 px. */
static inline void bars(const cv_t *c, int x, int by, int lit, uint16_t on) {
    for (int i = 0; i < 4; i++) rect(c, x + i * 3, by - 3 - i * 3, 2, 3 + i * 3, i < lit ? on : C_GREY);
}

/* A small document (a file): page with a folded corner, w x h, top-left (x, y). */
static inline void doc_s(const cv_t *c, int x, int y, int w, int h, uint16_t col) {
    int f = w / 3;
    rect(c, x, y, w - f, 1, col);
    rect(c, x, y, 1, h, col);
    rect(c, x, y + h - 1, w, 1, col);
    rect(c, x + w - 1, y + f, 1, h - f, col);
    thick_line(c, x + w - f, y, x + w - 1, y + f, 1, col);
    rect(c, x + w - f, y, 1, f + 1, col);
    rect(c, x + w - f, y + f, f, 1, col);
}
