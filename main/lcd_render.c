/* Scene renderer: pure drawing into RGB565 bands.  See lcd_render.h.
 *
 * Every picture is built from a handful of primitives (rectangles, discs, ring sectors, thick lines, a scaled
 * bitmap font) so the same code draws both orientations: a layout function gets the logical canvas size
 * (160x80 or 80x160) and places things relative to it.  Text is what lcd_scene.c formatted (the product name, the
 * ID, numbers with units, an ASCII file or Wi-Fi name); at most one hero + two secondary lines + the status icons
 * per picture.  Landscape zones: top line y 2..14, hero y 18..54, second line y 58..70, bottom line y 72..75 (time
 * or progress, always the accent blue).  The ID is white on every stick.  Colour is a helper, never the only
 * difference between two pictures. */
#include "lcd_render.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "font_lookup.h"

#define RGB(r, g, b) ((uint16_t)((((r) >> 3) << 11) | (((g) >> 2) << 5) | ((b) >> 3)))
#define C_BLACK  RGB(0, 0, 0)
#define C_WHITE  RGB(255, 255, 255)
#define C_GREY   RGB(70, 70, 70)
#define C_GREEN  RGB(40, 220, 90)
#define C_RED    RGB(255, 60, 50)
#define C_ACC    RGB(0x69, 0x8A, 0xC8)   /* the app's one blue: link, time, progress */
#define C_SOFT   RGB(165, 168, 175)      /* secondary text: the product name, units */
#define C_DIM    RGB(40, 40, 40)         /* the track under a line */
#define C_AMBER  RGB(255, 170, 0)

uint16_t lcd_rgb565(uint32_t rgb) { return RGB((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF); }

typedef struct {
    uint16_t *buf;
    int row0, rows;      /* the band of panel rows this call fills */
    int rot;
    int lw, lh;          /* logical size */
} cv_t;

/* Maps a logical pixel to its panel pixel; false when it is off the canvas or outside this call's band. */
static int map(const cv_t *c, int x, int y, int *ox, int *oy) {
    if ((unsigned)x >= (unsigned)c->lw || (unsigned)y >= (unsigned)c->lh) return 0;
    int px, py;
    switch (c->rot) {
    case 1:  px = LCD_PANEL_W - 1 - y; py = x; break;                       /* portrait, top towards the right */
    case 2:  px = LCD_PANEL_W - 1 - x; py = LCD_PANEL_H - 1 - y; break;     /* landscape upside down */
    case 3:  px = y; py = LCD_PANEL_H - 1 - x; break;                       /* portrait, top towards the left */
    default: px = x; py = y; break;
    }
    py -= c->row0;
    if ((unsigned)py >= (unsigned)c->rows) return 0;
    *ox = px;
    *oy = py;
    return 1;
}

static void put(const cv_t *c, int x, int y, uint16_t col) {
    int px, py;
    if (map(c, x, y, &px, &py)) c->buf[py * LCD_PANEL_W + px] = col;
}

static void rect(const cv_t *c, int x, int y, int w, int h, uint16_t col) {
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) put(c, x + i, y + j, col);
}

static void disc(const cv_t *c, int cx, int cy, int r, uint16_t col) {
    for (int j = -r; j <= r; j++)
        for (int i = -r; i <= r; i++)
            if (i * i + j * j <= r * r) put(c, cx + i, cy + j, col);
}

/* Ring sector: radii ri..ro, angles a0..a1 in degrees clockwise from twelve o'clock (a1 may exceed 360). */
static void sector(const cv_t *c, int cx, int cy, int ro, int ri, int a0, int a1, uint16_t col) {
    for (int j = -ro; j <= ro; j++) {
        for (int i = -ro; i <= ro; i++) {
            int d2 = i * i + j * j;
            if (d2 > ro * ro || d2 < ri * ri) continue;
            int qx, qy;
            if (!map(c, cx + i, cy + j, &qx, &qy)) continue;      /* not in this band: skip the atan2f */
            float a = atan2f((float)i, (float)-j) * (180.0f / 3.14159265f);   /* 0 = up, clockwise */
            if (a < 0) a += 360.0f;
            if ((a >= (float)a0 && a <= (float)a1) || (a + 360.0f >= (float)a0 && a + 360.0f <= (float)a1))
                put(c, cx + i, cy + j, col);
        }
    }
}

static void thick_line(const cv_t *c, int x0, int y0, int x1, int y1, int t, uint16_t col) {
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, sx = x0 < x1 ? 1 : -1;
    int dy = y1 > y0 ? y0 - y1 : y1 - y0, sy = y0 < y1 ? 1 : -1;   /* dy <= 0 */
    int err = dx + dy;
    for (;;) {
        rect(c, x0 - t / 2, y0 - t / 2, t, t, col);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

static int edge(int ax, int ay, int bx, int by, int px, int py) { return (bx - ax) * (py - ay) - (by - ay) * (px - ax); }

static void tri_fill(const cv_t *c, int x0, int y0, int x1, int y1, int x2, int y2, uint16_t col) {
    int minx = x0 < x1 ? (x0 < x2 ? x0 : x2) : (x1 < x2 ? x1 : x2);
    int maxx = x0 > x1 ? (x0 > x2 ? x0 : x2) : (x1 > x2 ? x1 : x2);
    int miny = y0 < y1 ? (y0 < y2 ? y0 : y2) : (y1 < y2 ? y1 : y2);
    int maxy = y0 > y1 ? (y0 > y2 ? y0 : y2) : (y1 > y2 ? y1 : y2);
    for (int y = miny; y <= maxy; y++)
        for (int x = minx; x <= maxx; x++) {
            int a = edge(x0, y0, x1, y1, x, y), b = edge(x1, y1, x2, y2, x, y), d = edge(x2, y2, x0, y0, x, y);
            if ((a >= 0 && b >= 0 && d >= 0) || (a <= 0 && b <= 0 && d <= 0)) put(c, x, y, col);
        }
}

/* ---- text: the font scaled sx by sy, drawn tight (ink only) ---- */

#define CAP_TOP 4      /* the capitals and digits ink rows 4..13 of the 16-row cell */
#define CAP_H   10

static int glyph_w(char ch) {
    int x0, x1;
    if (ch == ' ') return 4;
    if (!font_ink((unsigned char)ch, &x0, &x1, NULL, NULL)) return 4;
    return x1 - x0 + 1;
}

/* Width in pixels of s at horizontal scale sx; glyphs are one font pixel apart. */
static int text_w(const char *s, int sx) {
    int w = 0, n = 0;
    for (; *s; s++, n++) w += glyph_w(*s) * sx;
    return n ? w + (n - 1) * sx : 0;
}

/* Draws s with the top of its capitals at y, left edge at x; returns the width. */
static int text(const cv_t *c, int x, int y, const char *s, int sx, int sy, uint16_t col) {
    int x0 = x;
    for (; *s; s++) {
        int ix0, ix1;
        if (*s != ' ' && font_ink((unsigned char)*s, &ix0, &ix1, NULL, NULL)) {
            const uint16_t *rows = font_rows((unsigned char)*s);
            for (int r = CAP_TOP; r < 16; r++)
                for (int k = ix0; k <= ix1; k++)
                    if (rows[r] & (uint16_t)(0x8000u >> k)) rect(c, x + (k - ix0) * sx, y + (r - CAP_TOP) * sy, sx, sy, col);
        }
        x += glyph_w(*s) * sx + sx;
    }
    return x - sx - x0;
}

static int text_c(const cv_t *c, int cx, int y, const char *s, int sx, int sy, uint16_t col) {
    int w = text_w(s, sx);
    text(c, cx - w / 2, y, s, sx, sy, col);
    return w;
}

/* ---- icons ---- */

static void check(const cv_t *c, int cx, int cy, int r, int t, uint16_t col) {
    thick_line(c, cx - r * 45 / 100, cy + r * 5 / 100, cx - r * 10 / 100, cy + r * 38 / 100, t, col);
    thick_line(c, cx - r * 10 / 100, cy + r * 38 / 100, cx + r * 52 / 100, cy - r * 34 / 100, t, col);
}

static void cross(const cv_t *c, int cx, int cy, int r, int t, uint16_t col) {
    thick_line(c, cx - r, cy - r, cx + r, cy + r, t, col);
    thick_line(c, cx - r, cy + r, cx + r, cy - r, t, col);
}

/* An SD card w x h, centre (cx, cy): outline with the cut corner and three contacts. */
static void card(const cv_t *c, int cx, int cy, int w, int h, uint16_t col) {
    int x = cx - w / 2, y = cy - h / 2, t = 3, ch = w / 3;
    rect(c, x, y, t, h, col);
    rect(c, x, y + h - t, w, t, col);
    rect(c, x + w - t, y + ch, t, h - ch, col);
    rect(c, x, y, w - ch, t, col);
    thick_line(c, x + w - ch, y + 1, x + w - 2, y + ch, t, col);
    for (int i = 0; i < 3; i++) rect(c, x + 6 + i * 6, y + 6, 3, 9, col);
}

static void arrow_down(const cv_t *c, int cx, int top, int h, uint16_t col) {
    int head = h * 45 / 100;
    rect(c, cx - 2, top, 5, h - head + 1, col);
    tri_fill(c, cx - head, top + h - head, cx + head, top + h - head, cx, top + h, col);
}

/* A padlock w wide with its shackle; returns nothing, drawn with its top at ty, centred on cx. */
static void lock(const cv_t *c, int cx, int ty, int w, uint16_t col) {
    int t = w / 6 < 2 ? 2 : w / 6, ro = w * 3 / 10 + 1, bh = w * 3 / 4, ah = ro + w / 8;
    int by = ty + ah;
    sector(c, cx, ty + ro, ro, ro - t, 270, 450, col);
    rect(c, cx - ro, ty + ro, t, by - ty - ro + 1, col);
    rect(c, cx + ro - t + 1, ty + ro, t, by - ty - ro + 1, col);
    rect(c, cx - w / 2, by, w, bh, col);
    rect(c, cx - w / 12 - 1, by + bh / 4, w / 6 + 2, bh / 3, C_BLACK);                /* keyhole */
    rect(c, cx - 1, by + bh / 4 + bh / 3, 3, bh / 4, C_BLACK);
}

static void phone(const cv_t *c, int cx, int cy, int w, int h, uint16_t col) {
    int x = cx - w / 2, y = cy - h / 2, t = 2;
    rect(c, x, y, w, t, col);
    rect(c, x, y + h - t, w, t, col);
    rect(c, x, y, t, h, col);
    rect(c, x + w - t, y, t, h, col);
    rect(c, cx - w / 4, y + h - 6, w / 2, 2, col);                                     /* the home bar */
}

/* Waves around a dot, pointing at direction dir (degrees clockwise from up): lit arcs 1..n of 3. */
static void waves(const cv_t *c, int cx, int cy, int dir, int unit, int lit, uint16_t on, uint16_t off) {
    disc(c, cx, cy, unit / 2 + 1, on);
    for (int i = 0; i < 3; i++) {
        int ro = unit * (2 + 2 * i) + unit / 2 + 1, ri = ro - (unit * 3 / 4 > 2 ? unit * 3 / 4 : 2);
        sector(c, cx, cy, ro, ri, dir - 42 + 360, dir + 42 + 360, i < lit ? on : off);
    }
}

static void warning(const cv_t *c, int cx, int cy, int w, int h, int t, uint16_t col) {
    int x0 = cx, y0 = cy - h / 2, x1 = cx - w / 2, y1 = cy + h / 2, x2 = cx + w / 2, y2 = cy + h / 2;
    thick_line(c, x0, y0 + 1, x1 + 1, y1 - 1, t, col);
    thick_line(c, x0, y0 + 1, x2 - 1, y2 - 1, t, col);
    thick_line(c, x1 + 1, y1 - 1, x2 - 1, y2 - 1, t, col);
    rect(c, cx - t / 2, cy - h / 6, t, h * 3 / 10, col);
    rect(c, cx - t / 2, cy + h / 6, t, t, col);
}

static void dots(const cv_t *c, int x, int y, int step, int r, int lit, uint16_t on) {
    for (int i = 0; i < 3; i++) disc(c, x + i * step, y, r, i == lit ? on : C_GREY);
}

static void ring(const cv_t *c, int cx, int cy, int r, int t, int perm, uint16_t col) {
    sector(c, cx, cy, r, r - t, 0, 360, C_GREY);
    if (perm > 0) sector(c, cx, cy, r, r - t, 0, perm >= 1000 ? 360 : perm * 360 / 1000, col);
}

/* The 48x48 logo placeholder: a neutral mark (dashed square, ring and dot).  The real logo replaces this one
 * function (48x48, centred on cx, top at ty). */
static void logo48(const cv_t *c, int cx, int ty) {
    int x = cx - 24;
    for (int i = 0; i < 48; i += 8) {
        rect(c, x + i, ty, 4, 2, C_GREY); rect(c, x + i, ty + 46, 4, 2, C_GREY);
        rect(c, x, ty + i, 2, 4, C_GREY); rect(c, x + 46, ty + i, 2, 4, C_GREY);
    }
    sector(c, cx, ty + 24, 12, 9, 0, 360, C_GREY);
    disc(c, cx, ty + 24, 4, C_GREY);
}

static void refresh_arrow(const cv_t *c, int cx, int cy, int r, uint16_t col) {
    int t = r / 4 > 3 ? r / 4 : 3;
    sector(c, cx, cy, r, r - t, 40, 330, col);
    /* arrowhead at the sector's start (40 degrees), pointing clockwise */
    int hx = cx + (int)(sinf(40.0f * 3.14159265f / 180) * (float)(r - t / 2));
    int hy = cy - (int)(cosf(40.0f * 3.14159265f / 180) * (float)(r - t / 2));
    tri_fill(c, hx - t * 2 + 1, hy - t / 2, hx + t * 2, hy - t, hx + t, hy + t * 2, col);
}

static void chevron(const cv_t *c, int cx, int cy, int w, int t, uint16_t col) {
    thick_line(c, cx - w, cy + w / 2, cx, cy - w / 2, t, col);
    thick_line(c, cx, cy - w / 2, cx + w, cy + w / 2, t, col);
}

/* ---- round-2 glyphs: the status icons, the Bluetooth rune, the hold hint ---- */

/* The Bluetooth rune, h tall, centred on (cx, cy). */
static void bt_rune(const cv_t *c, int cx, int cy, int h, int t, uint16_t col) {
    int top = cy - h / 2, bot = cy + h / 2, q = h / 4, x0 = cx - h / 8;
    thick_line(c, x0, top, x0, bot, t, col);
    thick_line(c, x0, top, x0 + q, cy - q, t, col);
    thick_line(c, x0 + q, cy - q, x0 - q, cy + q, t, col);
    thick_line(c, x0, bot, x0 + q, cy + q, t, col);
    thick_line(c, x0 + q, cy + q, x0 - q, cy - q, t, col);
}

/* A small SD card, w x h, top-left (x, y). */
static void card_s(const cv_t *c, int x, int y, int w, int h, uint16_t col) {
    int ch = w / 3;
    rect(c, x, y, 2, h, col);
    rect(c, x, y + h - 2, w, 2, col);
    rect(c, x + w - 2, y + ch, 2, h - ch, col);
    rect(c, x, y, w - ch, 2, col);
    thick_line(c, x + w - ch, y, x + w - 1, y + ch, 2, col);
}

/* A small phone, w x h, top-left (x, y): filled when an app is connected, an outline when it is only paired (the
 * two differ in shape, not only in colour). */
static void phone_s(const cv_t *c, int x, int y, int w, int h, int filled, uint16_t col) {
    if (filled) {
        rect(c, x, y, w, h, col);
        rect(c, x + w / 2 - 1, y + h - 3, 2, 2, C_BLACK);
        return;
    }
    rect(c, x, y, w, 2, col); rect(c, x, y, 2, h, col); rect(c, x + w - 2, y, 2, h, col);
    rect(c, x, y + h - 4, w, 4, col);
    rect(c, x + w / 2 - 1, y + h - 3, 2, 2, C_BLACK);
}

/* Wi-Fi signal: four bars 2 px wide, bottom at by, left at x; lit 0..4, the others grey.  11 x 12 px. */
static void bars(const cv_t *c, int x, int by, int lit, uint16_t on) {
    for (int i = 0; i < 4; i++) rect(c, x + i * 3, by - 3 - i * 3, 2, 3 + i * 3, i < lit ? on : C_GREY);
}

/* A small document (a file): page with a folded corner, w x h, top-left (x, y). */
static void doc_s(const cv_t *c, int x, int y, int w, int h, uint16_t col) {
    int f = w / 3;
    rect(c, x, y, w - f, 1, col);
    rect(c, x, y, 1, h, col);
    rect(c, x, y + h - 1, w, 1, col);
    rect(c, x + w - 1, y + f, 1, h - f, col);
    thick_line(c, x + w - f, y, x + w - 1, y + f, 1, col);
    rect(c, x + w - f, y, 1, f + 1, col);
    rect(c, x + w - f, y + f, f, 1, col);
}

/* "Hold the button": the button (a dot) inside the blue ring SC_HOLD_PAIR fills while it is held, three quarters
 * full. */
static void hold_glyph(const cv_t *c, int cx, int cy, int r) {
    sector(c, cx, cy, r, r - 3, 0, 360, C_GREY);
    sector(c, cx, cy, r, r - 3, 0, 270, C_ACC);
    disc(c, cx, cy, r - 6, C_WHITE);
}

static void arrow_right(const cv_t *c, int x, int cy, int w, uint16_t col) {
    rect(c, x, cy - 1, w - 5, 3, col);
    tri_fill(c, x + w - 6, cy - 5, x + w - 6, cy + 5, x + w, cy, col);
}

/* The time / progress line: grey track, blue share, 4 px tall. */
static void line_at(const cv_t *c, int x, int y, int w, int perm) {
    rect(c, x, y, w, 4, C_DIM);
    if (perm > 0) rect(c, x, y, w * (perm > 1000 ? 1000 : perm) / 1000, 4, C_ACC);
}

/* s drawn at scale 1 so it fits in w pixels: when it does not, characters before its last '.' go and ".." stands
 * where they were ("flowergar..pes" keeps the extension).  Returns the width drawn; (x, y) is its left top. */
static int text_fit(const cv_t *c, int x, int y, const char *s, int w, uint16_t col, int centre) {
    char b[LS_TEXT_CAP + 2];
    snprintf(b, sizeof b, "%s", s);
    const char *dot = strrchr(s, '.');
    size_t tail = dot && dot != s ? strlen(dot) : 0, n = strlen(b);
    while (n > tail + 1 && text_w(b, 1) > w) {
        size_t keep = n - tail - 1;                       /* drop one more character of the stem */
        if (keep < 1) break;
        snprintf(b, sizeof b, "%.*s..%s", (int)keep, s, s + strlen(s) - tail);
        n = keep + tail;
    }
    int tw = text_w(b, 1);
    if (tw > w) return 0;                                 /* nothing that fits: draw nothing rather than clip */
    text(c, centre ? x - tw / 2 : x, y, b, 1, 1, col);
    return tw;
}

/* The idle face's status icons, right-aligned ending at x_end, top y: [phone] [bars] [card].  Returns the width. */
static int status_icons(const cv_t *c, int x_end, int y, const lcd_scene_t *s, int measure) {
    int w = 9;
    if (s->status & LS_ST_WIFI) w += 15;
    if (s->status & LS_ST_BONDED) w += 14;
    if (measure) return w;
    int x = x_end - 9;
    card_s(c, x, y, 9, 12, C_WHITE);
    if (s->status & LS_ST_WIFI) { x -= 15; bars(c, x, y + 12, s->bars, C_WHITE); }
    if (s->status & LS_ST_BONDED) {
        x -= 14;
        int app = (s->status & LS_ST_APP) != 0;
        phone_s(c, x, y - 1, 9, 14, app, app ? C_WHITE : C_GREY);
    }
    return w;
}

/* "hold 2s -> Bluetooth", centred on cx, middle at cy. */
static void hint_row(const cv_t *c, int cx, int cy, int r) {
    int w2 = text_w("2s", 1), w = 2 * r + 3 + w2 + 4 + 12 + 4 + 10, x = cx - w / 2;
    hold_glyph(c, x + r, cy, r);
    x += 2 * r + 3;
    text(c, x, cy - 5, "2s", 1, 1, C_WHITE);
    x += w2 + 4;
    arrow_right(c, x, cy, 12, C_SOFT);
    x += 16;
    bt_rune(c, x + 5, cy, 2 * r + 2, 2, C_ACC);
}

/* The card line: [file] 38   12 GB free (either half missing when lcd_scene.c did not know it), centred on cx. */
static void card_row(const cv_t *c, int cx, int y, const lcd_scene_t *s) {
    int w1 = s->files[0] ? 12 + text_w(s->files, 1) : 0;
    int w2 = s->free_[0] ? text_w(s->free_, 1) + 4 + text_w("free", 1) : 0;
    int gap = w1 && w2 ? 14 : 0, x = cx - (w1 + gap + w2) / 2;
    if (w1) { doc_s(c, x, y - 1, 9, 12, C_WHITE); text(c, x + 12, y, s->files, 1, 1, C_WHITE); x += w1 + gap; }
    if (w2) { x += text(c, x, y, s->free_, 1, 1, C_WHITE) + 4; text(c, x, y, "free", 1, 1, C_SOFT); }
}

/* ---- scenes ---- */

static void two_lines(const cv_t *c, const char *id, int top, int sx, int sy, uint16_t col, int portrait, int gap) {
    int n = (int)strlen(id);
    if (!portrait || n < 4) { text_c(c, c->lw / 2, top, id, sx, sy, col); return; }
    char a[3] = { id[0], id[1], 0 }, b[3] = { id[2], id[3], 0 };
    text_c(c, c->lw / 2, top, a, sx, sy, col);
    text_c(c, c->lw / 2, top + CAP_H * sy + gap, b, sx, sy, col);
}

/* ---- the connection code scene: its layout is a function of its own, so a test can check the boxes ---- */

#define CODE_LOCK_W 10   /* the padlock of the top line */
#define CODE_SX 3
#define CODE_SY 4

static void code_groups(const lcd_scene_t *s, char g1[4], char g2[4]) {
    char b[8];
    snprintf(b, sizeof b, "%06u", (unsigned)(s->value % 1000000u));
    memcpy(g1, b, 3); g1[3] = 0;
    memcpy(g2, b + 3, 3); g2[3] = 0;
}

/* The padlock's drawn box for lock(): its top at ty, centred on cx (mirrors lock()'s own arithmetic). */
static lcd_box_t lock_box(int cx, int ty, int w) {
    int ro = w * 3 / 10 + 1, bh = w * 3 / 4, ah = ro + w / 8;
    lcd_box_t b = { cx - w / 2, ty, w, ah + bh };
    return b;
}

/* The code scene's top line: "HoopLoop Stick <ID>" in landscape (the name the chooser listed), the ID alone in
 * portrait (80 px hold no more). */
static void code_name(const lcd_scene_t *s, char out[24]) {
    if (s->rot & 1) snprintf(out, 24, "%s", s->stick);
    else            snprintf(out, 24, "HoopLoop Stick %s", s->stick);
}

void lcd_code_layout(const lcd_scene_t *s, lcd_code_layout_t *o) {
    int portrait = s->rot & 1;
    int W = portrait ? LCD_PANEL_H : LCD_PANEL_W, cx = W / 2;
    char g1[4], g2[4], nm[24];
    code_groups(s, g1, g2);
    code_name(s, nm);
    int w1 = text_w(g1, CODE_SX), w2 = text_w(g2, CODE_SX), h = CAP_H * CODE_SY;
    int nw = text_w(nm, 1), hw = CODE_LOCK_W + 5 + nw, x0 = cx - hw / 2;   /* the top line: lock + name, centred */
    o->lock = lock_box(x0 + CODE_LOCK_W / 2, 2, CODE_LOCK_W);
    lcd_box_t nb = { x0 + CODE_LOCK_W + 5, 4, nw, CAP_H + 2 };            /* + 2: the descender of the 'p' */
    o->name = nb;
    if (portrait) {
        lcd_box_t g1b = { cx - w1 / 2, 36, w1, h }, g2b = { cx - w2 / 2, 88, w2, h }, bb = { 8, 148, 64, 4 };
        o->grp[0] = g1b; o->grp[1] = g2b; o->bar = bb;
    } else {
        lcd_box_t g1b = { cx - 36 - w1 / 2, 22, w1, h }, g2b = { cx + 36 - w2 / 2, 22, w2, h }, bb = { 8, 72, 144, 4 };
        o->grp[0] = g1b; o->grp[1] = g2b; o->bar = bb;
    }
}

/* ---- the round-2 scenes, one function each, both orientations ---- */

static void draw_idle(const cv_t *c, const lcd_scene_t *s, int L) {
    if (L) {
        text(c, 4, 2, "HoopLoop Stick", 1, 1, C_SOFT);
        status_icons(c, 157, 2, s, 0);
        text_c(c, 80, 20, s->stick, 3, 3, C_WHITE);
        if (!(s->status & LS_ST_BONDED)) hint_row(c, 80, 64, 8);
        else card_row(c, 80, 61, s);
        return;
    }
    text_c(c, 40, 4, "HoopLoop", 1, 1, C_SOFT);
    text_c(c, 40, 17, "Stick", 1, 1, C_SOFT);
    int iw = status_icons(c, 0, 0, s, 1);
    status_icons(c, 40 + iw / 2, 34, s, 0);
    two_lines(c, s->stick, 56, 3, 3, C_WHITE, 1, 6);
    if (!(s->status & LS_ST_BONDED)) {
        hold_glyph(c, 24, 136, 9);
        text(c, 38, 131, "2s", 1, 1, C_WHITE);
        bt_rune(c, 40, 152, 12, 2, C_ACC);
        return;
    }
    if (s->files[0]) {
        int w1 = 12 + text_w(s->files, 1), x = 40 - w1 / 2;
        doc_s(c, x, 129, 9, 12, C_WHITE);
        text(c, x + 12, 130, s->files, 1, 1, C_WHITE);
    }
    if (s->free_[0]) {
        int w2 = text_w(s->free_, 1) + 4 + text_w("free", 1), x = 40 - w2 / 2;
        x += text(c, x, 146, s->free_, 1, 1, C_WHITE) + 4;
        text(c, x, 146, "free", 1, 1, C_SOFT);
    }
}

static void draw_pair(const cv_t *c, const lcd_scene_t *s, int L) {
    if (L) {
        const char *nm = "HoopLoop Stick";
        int w = 9 + 5 + text_w(nm, 1), x0 = 80 - w / 2;
        bt_rune(c, x0 + 4, 8, 12, 2, C_ACC);
        text(c, x0 + 14, 3, nm, 1, 1, C_WHITE);
        text_c(c, 80, 22, s->stick, 4, 4, C_WHITE);
        line_at(c, 8, 72, 144, s->ring);
        return;
    }
    bt_rune(c, 40, 11, 14, 2, C_ACC);
    text_c(c, 40, 24, "HoopLoop", 1, 1, C_WHITE);
    text_c(c, 40, 37, "Stick", 1, 1, C_WHITE);
    two_lines(c, s->stick, 60, 3, 3, C_WHITE, 1, 8);
    line_at(c, 8, 148, 64, s->ring);
}

/* The top line of SC_RECEIVING: a blue down arrow, then the name (or a file icon and the extension). */
static void rx_top(const cv_t *c, const lcd_scene_t *s, int x, int y, int w) {
    arrow_down(c, x + 4, y - 1, 12, C_ACC);
    x += 11; w -= 11;
    if (s->flags & LS_F_DOC) { doc_s(c, x, y - 1, 9, 12, C_WHITE); x += 13; w -= 13; }
    if (s->top[0]) text_fit(c, x, y, s->top, w, C_WHITE, 0);
}

static void draw_receiving(const cv_t *c, const lcd_scene_t *s, int L) {
    char b[8];
    snprintf(b, sizeof b, "%u%%", (unsigned)s->value);
    if (L) {
        rx_top(c, s, 5, 3, 150);
        text_c(c, 80, 20, b, 3, 3, C_WHITE);
        if (s->sub[0]) text_c(c, 80, 58, s->sub, 1, 1, C_SOFT);
        line_at(c, 8, 72, 144, s->ring);
        return;
    }
    rx_top(c, s, 2, 4, 76);
    text_c(c, 40, 40, b, s->value >= 100 ? 2 : 3, 3, C_WHITE);
    const char *sl = strstr(s->sub, " / ");                    /* "640 / 1000 KB" on two lines: 80 px */
    if (sl) {
        char a[LS_TEXT_CAP];
        snprintf(a, sizeof a, "%.*s /", (int)(sl - s->sub), s->sub);
        text_c(c, 40, 92, a, 1, 1, C_SOFT);
        text_c(c, 40, 106, sl + 3, 1, 1, C_SOFT);
    }
    line_at(c, 8, 148, 64, s->ring);
}

static void draw_wifi(const cv_t *c, const lcd_scene_t *s, int L) {
    int joined = s->id == SC_WIFI_JOINED;
    if (L) {
        int bw = joined ? 6 + 11 : 0, tw = s->top[0] ? text_w(s->top, 1) : 0;
        if (tw > 150 - bw) tw = 0;
        int x = 80 - (tw + (tw ? bw : (joined ? 11 : 0))) / 2;
        if (tw) x += text(c, x, 3, s->top, 1, 1, C_WHITE) + 6;
        if (joined) bars(c, x, 14, s->bars, C_WHITE);
        if (joined) {
            waves(c, 56, 70, 0, 4, 3, C_WHITE, C_WHITE);
            disc(c, 112, 44, 18, C_GREEN); check(c, 112, 44, 18, 4, C_WHITE);
        } else {
            waves(c, 80, 70, 0, 5, s->anim + 1, C_ACC, C_GREY);
        }
        return;
    }
    if (s->top[0]) text_fit(c, 40, 6, s->top, 76, C_WHITE, 1);
    if (joined) {
        bars(c, 34, 34, s->bars, C_WHITE);
        disc(c, 40, 64, 16, C_GREEN); check(c, 40, 64, 16, 4, C_WHITE);
        waves(c, 40, 140, 0, 4, 3, C_WHITE, C_WHITE);
    } else {
        waves(c, 40, 120, 0, 5, s->anim + 1, C_ACC, C_GREY);
    }
}

/* Card scenes with a label: the card + its mark, the label (scale 2 when it is short, else 1) and a second line. */
static void draw_card_label(const cv_t *c, const lcd_scene_t *s, int L) {
    int unread = s->id == SC_CARD_UNREADABLE, known = s->top[0] || s->sub[0];
    if (L) {
        int ccx = known || !unread ? 36 : 80;
        card(c, ccx, 40, 40, 52, C_WHITE);
        if (unread) text_c(c, ccx, 30, "?", 3, 3, C_AMBER);
        int big = text_w(s->top, 2) <= 80;
        if (s->top[0] && big) text(c, 74, 18, s->top, 2, 2, C_WHITE);
        else if (s->top[0]) text_fit(c, 74, 24, s->top, 82, C_WHITE, 0);
        if (s->sub[0]) text_fit(c, 74, 48, s->sub, 82, C_SOFT, 0);
        if (!unread) dots(c, s->top[0] ? 82 : 92, s->top[0] ? 56 : 40, 12, 3, s->anim, C_ACC);
        return;
    }
    card(c, 40, 42, 40, 52, C_WHITE);
    if (unread) text_c(c, 40, 32, "?", 3, 3, C_AMBER);
    int big = text_w(s->top, 2) <= 76;
    if (s->top[0] && big) text_c(c, 40, 84, s->top, 2, 2, C_WHITE);
    else if (s->top[0]) text_fit(c, 40, 88, s->top, 76, C_WHITE, 1);
    if (s->sub[0]) text_fit(c, 40, 112, s->sub, 76, C_SOFT, 1);
    if (!unread) dots(c, 26, 134, 14, 3, s->anim, C_ACC);
}

static void draw_scene(const cv_t *c, const lcd_scene_t *s) {
    int L = c->lw > c->lh;              /* landscape */
    int W = c->lw, H = c->lh, cx = W / 2, cy = H / 2;
    char b[16];

    switch (s->id) {
    case SC_BOOT:
        if (L) { logo48(c, cx, 6); dots(c, cx - 14, 68, 14, 3, s->anim, C_AMBER); }
        else   { logo48(c, cx, 52); dots(c, cx - 14, 124, 14, 3, s->anim, C_AMBER); }
        break;

    case SC_IDLE: case SC_IDLE_APP:
        draw_idle(c, s, L);
        break;

    case SC_PAIR_OPEN:
        draw_pair(c, s, L);
        break;

    case SC_CODE: {
        lcd_code_layout_t cl;
        char g1[4], g2[4], nm[24];
        lcd_code_layout(s, &cl);
        code_groups(s, g1, g2);
        code_name(s, nm);
        lock(c, cl.lock.x + cl.lock.w / 2, cl.lock.y, CODE_LOCK_W, C_WHITE);
        text(c, cl.name.x, cl.name.y, nm, 1, 1, C_WHITE);
        text(c, cl.grp[0].x, cl.grp[0].y, g1, CODE_SX, CODE_SY, C_WHITE);
        text(c, cl.grp[1].x, cl.grp[1].y, g2, CODE_SX, CODE_SY, C_WHITE);
        line_at(c, cl.bar.x, cl.bar.y, cl.bar.w, s->ring);
        break;
    }

    case SC_WRONG_CODE:
        if (L) { lock(c, 52, 16, 34, C_WHITE); cross(c, 108, 40, 16, 7, C_RED); }
        else   { lock(c, cx, 20, 34, C_WHITE); cross(c, cx, 108, 16, 7, C_RED); }
        break;

    case SC_CONNECTED:
        if (L) { phone(c, 46, cy, 26, 50, C_WHITE); disc(c, 108, cy, 25, C_GREEN); check(c, 108, cy, 25, 6, C_WHITE); }
        else   { phone(c, cx, 36, 26, 50, C_WHITE); disc(c, cx, 112, 25, C_GREEN); check(c, cx, 112, 25, 6, C_WHITE); }
        break;

    case SC_RECEIVING:
        draw_receiving(c, s, L);
        break;

    case SC_BUSY_DISK:
        if (L) { card(c, 54, cy, 36, 46, C_WHITE); dots(c, 92, cy, 14, 4, s->anim, C_AMBER); }
        else   { card(c, cx, 52, 36, 46, C_WHITE); dots(c, cx - 14, 104, 14, 4, s->anim, C_AMBER); }
        break;

    case SC_PREPARING:
        draw_card_label(c, s, L);
        break;

    case SC_DONE:
        disc(c, cx, cy, L ? 32 : 32, C_GREEN); check(c, cx, cy, 32, 7, C_WHITE);
        break;

    case SC_FAILED:
        sector(c, cx, cy, 32, 27, 0, 360, C_RED); cross(c, cx, cy, 14, 6, C_RED);
        break;

    case SC_NO_CARD:
        card(c, cx, cy, 40, 52, C_WHITE);
        thick_line(c, cx - 30, cy + 32, cx + 30, cy - 32, 5, C_RED);
        break;

    case SC_CARD_UNREADABLE:
        draw_card_label(c, s, L);
        break;

    case SC_CARD_READONLY:
        if (L) { card(c, 66, cy, 36, 46, C_WHITE); lock(c, 104, 40, 20, C_WHITE); }
        else   { card(c, cx, 52, 36, 46, C_WHITE); lock(c, cx, 100, 20, C_WHITE); }
        break;

    case SC_WIFI_FAILED:
        if (L) { waves(c, 46, 62, 0, 4, 3, C_WHITE, C_WHITE); cross(c, 112, 40, 14, 6, C_RED); }
        else   { waves(c, cx, 70, 0, 4, 3, C_WHITE, C_WHITE); cross(c, cx, 122, 14, 6, C_RED); }
        break;

    case SC_IDENTIFY:                   /* one colour for every stick: the accent blue, then the ID on black */
        if (s->anim == 0) {
            rect(c, 0, 0, W, H, C_ACC);
            if (L) two_lines(c, s->stick, 20, 4, 4, C_BLACK, 0, 0); else two_lines(c, s->stick, 34, 4, 4, C_BLACK, 1, 14);
        } else {
            if (L) two_lines(c, s->stick, 20, 4, 4, C_WHITE, 0, 0); else two_lines(c, s->stick, 34, 4, 4, C_WHITE, 1, 14);
        }
        break;

    case SC_REFRESH:
        refresh_arrow(c, cx, cy, 26, C_WHITE);
        break;

    case SC_HOLD_PAIR:                  /* the ring fills around the rune the pairing screen shows */
        ring(c, cx, cy, 36, 5, s->ring, C_ACC);
        bt_rune(c, cx, cy, 36, 4, C_WHITE);
        break;

    case SC_WIFI_CONNECTING: case SC_WIFI_JOINED:
        draw_wifi(c, s, L);
        break;

    case SC_HOLD_RESET:
        ring(c, cx, cy, 36, 5, s->ring, C_RED);
        snprintf(b, sizeof b, "%u", (unsigned)s->value);
        text_c(c, cx, cy - 20, b, 4, 4, C_WHITE);
        break;

    case SC_RELEASE_RESET:
        sector(c, cx, cy, 36, 31, 0, 360, C_GREY);
        if (s->ring > 0) sector(c, cx, cy, 36, 31, 0, s->ring >= 1000 ? 360 : s->ring * 360 / 1000, C_RED);
        chevron(c, cx, cy - 14, 11, 5, C_WHITE);
        chevron(c, cx, cy - 4, 11, 5, C_WHITE);
        disc(c, cx, cy + 14, 6, C_WHITE);
        break;

    case SC_ERROR:
        snprintf(b, sizeof b, "%02u", (unsigned)(s->value % 100u));
        if (L) { warning(c, 36, cy, 52, 46, 5, C_RED); text(c, 78, 20, b, 5, 4, C_WHITE); }
        else   { warning(c, cx, 44, 52, 46, 5, C_RED); text_c(c, cx, 90, b, 4, 4, C_WHITE); }
        break;

    default:
        break;
    }
}

void lcd_render_band(const lcd_scene_t *s, uint32_t now_ms, uint16_t *buf, int row0, int rows) {
    (void)now_ms;     /* the animations read s->anim, which lcd_scene.c derived from the same clock */
    if (rows <= 0 || !buf) return;
    for (int i = 0; i < rows * LCD_PANEL_W; i++) buf[i] = C_BLACK;
    cv_t c = { buf, row0, rows, s->rot & 3, 0, 0 };
    c.lw = (c.rot & 1) ? LCD_PANEL_H : LCD_PANEL_W;
    c.lh = (c.rot & 1) ? LCD_PANEL_W : LCD_PANEL_H;
    draw_scene(&c, s);
}

int lcd_render_differs(const lcd_scene_t *a, const lcd_scene_t *b) {
    return a->id != b->id || a->rot != b->rot || a->value != b->value || a->ring != b->ring || a->anim != b->anim ||
           a->status != b->status || a->bars != b->bars || a->flags != b->flags ||
           memcmp(a->stick, b->stick, sizeof a->stick) != 0 || strcmp(a->top, b->top) != 0 || strcmp(a->sub, b->sub) != 0 ||
           strcmp(a->files, b->files) != 0 || strcmp(a->free_, b->free_) != 0;
}
