/* Scene renderer: pure drawing into RGB565 bands.  See lcd_render.h.
 *
 * Every picture is built from a handful of primitives (rectangles, discs, ring sectors, thick lines, a scaled
 * bitmap font) so the same code draws both orientations: a layout function gets the logical canvas size
 * (160x80 or 80x160) and places things relative to it.  No words anywhere: icons, the stick ID, the code, numbers,
 * m:ss.  Colour is a helper, never the only difference between two pictures. */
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
#define C_BLUE   RGB(60, 130, 255)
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

static void bar(const cv_t *c, int x, int y, int w, int h, int perm, uint16_t col) {
    rect(c, x, y, w, 1, C_WHITE); rect(c, x, y + h - 1, w, 1, C_WHITE);
    rect(c, x, y, 1, h, C_WHITE); rect(c, x + w - 1, y, 1, h, C_WHITE);
    rect(c, x + 2, y + 2, (w - 4) * perm / 1000, h - 4, col);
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

/* ---- scenes ---- */

static void two_lines(const cv_t *c, const char *id, int top, int sx, int sy, uint16_t col, int portrait, int gap) {
    int n = (int)strlen(id);
    if (!portrait || n < 4) { text_c(c, c->lw / 2, top, id, sx, sy, col); return; }
    char a[3] = { id[0], id[1], 0 }, b[3] = { id[2], id[3], 0 };
    text_c(c, c->lw / 2, top, a, sx, sy, col);
    text_c(c, c->lw / 2, top + CAP_H * sy + gap, b, sx, sy, col);
}

/* ---- the connection code scene: its layout is a function of its own, so a test can check the boxes ---- */

#define LOCK_W  14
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

void lcd_code_layout(const lcd_scene_t *s, lcd_code_layout_t *o) {
    int portrait = s->rot & 1;
    int W = portrait ? LCD_PANEL_H : LCD_PANEL_W, cx = W / 2;
    char g1[4], g2[4];
    code_groups(s, g1, g2);
    int w1 = text_w(g1, CODE_SX), w2 = text_w(g2, CODE_SX), h = CAP_H * CODE_SY;
    o->lock = lock_box(cx, portrait ? 4 : 1, LOCK_W);
    if (portrait) {
        lcd_box_t g1b = { cx - w1 / 2, 36, w1, h }, g2b = { cx - w2 / 2, 88, w2, h }, bb = { 8, 144, 64, 8 };
        o->grp[0] = g1b; o->grp[1] = g2b; o->bar = bb;
    } else {
        lcd_box_t g1b = { cx - 36 - w1 / 2, 23, w1, h }, g2b = { cx + 36 - w2 / 2, 23, w2, h }, bb = { 10, 67, 140, 8 };
        o->grp[0] = g1b; o->grp[1] = g2b; o->bar = bb;
    }
}

static void draw_scene(const cv_t *c, const lcd_scene_t *s) {
    int L = c->lw > c->lh;              /* landscape */
    int W = c->lw, H = c->lh, cx = W / 2, cy = H / 2;
    uint16_t stick = lcd_rgb565(s->stick_rgb);
    char b[16];

    switch (s->id) {
    case SC_BOOT:
        if (L) { logo48(c, cx, 6); dots(c, cx - 14, 68, 14, 3, s->anim, C_AMBER); }
        else   { logo48(c, cx, 52); dots(c, cx - 14, 124, 14, 3, s->anim, C_AMBER); }
        break;

    case SC_IDLE: case SC_IDLE_APP:
        if (L) two_lines(c, s->stick, 20, 4, 4, stick, 0, 0);
        else   two_lines(c, s->stick, 34, 4, 4, stick, 1, 14);
        if (s->app_badge) { if (L) phone(c, 146, 16, 14, 26, C_WHITE); else phone(c, cx, 15, 14, 26, C_WHITE); }
        break;

    case SC_PAIR_OPEN:
        snprintf(b, sizeof b, "%u:%02u", (unsigned)(s->value / 60), (unsigned)(s->value % 60));
        if (L) {
            waves(c, 12, cy, 90, 4, s->anim + 1, C_BLUE, C_GREY);
            text(c, 56, 20, b, 4, 4, C_WHITE);
        } else {
            waves(c, cx, 44, 0, 4, s->anim + 1, C_BLUE, C_GREY);
            /* m:ss on one line, narrower and taller: two lines without the colon read as two numbers */
            int sx = text_w(b, 3) <= W - 4 ? 3 : 2;
            text_c(c, cx, 82, b, sx, 5, C_WHITE);
        }
        break;

    case SC_CODE: {
        lcd_code_layout_t cl;
        char g1[4], g2[4];
        lcd_code_layout(s, &cl);
        code_groups(s, g1, g2);
        lock(c, cl.lock.x + cl.lock.w / 2, cl.lock.y, LOCK_W, C_WHITE);
        text(c, cl.grp[0].x, cl.grp[0].y, g1, CODE_SX, CODE_SY, C_WHITE);
        text(c, cl.grp[1].x, cl.grp[1].y, g2, CODE_SX, CODE_SY, C_WHITE);
        bar(c, cl.bar.x, cl.bar.y, cl.bar.w, cl.bar.h, s->ring, C_BLUE);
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
        snprintf(b, sizeof b, "%u", (unsigned)s->value);
        if (L) {
            card(c, 28, 30, 36, 46, C_WHITE); arrow_down(c, 28, 24, 24, C_WHITE);
            text_c(c, 104, 12, b, 4, 4, C_WHITE);
            bar(c, 10, 62, 140, 10, s->ring, C_AMBER);
        } else {
            card(c, cx, 30, 36, 46, C_WHITE); arrow_down(c, cx, 24, 24, C_WHITE);
            text_c(c, cx, 66, b, 3, 4, C_WHITE);
            bar(c, 8, 136, 64, 10, s->ring, C_AMBER);
        }
        break;

    case SC_BUSY_DISK:
        if (L) { card(c, 54, cy, 36, 46, C_WHITE); dots(c, 92, cy, 14, 4, s->anim, C_AMBER); }
        else   { card(c, cx, 52, 36, 46, C_WHITE); dots(c, cx - 14, 104, 14, 4, s->anim, C_AMBER); }
        break;

    case SC_PREPARING:
        if (L) { card(c, 44, cy, 36, 46, C_WHITE); warning(c, 108, 36, 44, 38, 4, C_AMBER); dots(c, 94, 68, 14, 3, s->anim, C_AMBER); }
        else   { card(c, cx, 42, 36, 46, C_WHITE); warning(c, cx, 100, 44, 38, 4, C_AMBER); dots(c, cx - 14, 138, 14, 3, s->anim, C_AMBER); }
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
        card(c, cx, cy, 44, 58, C_WHITE);
        text_c(c, cx, cy - 12, "?", 4, 3, C_AMBER);
        break;

    case SC_CARD_READONLY:
        if (L) { card(c, 66, cy, 36, 46, C_WHITE); lock(c, 104, 40, 20, C_WHITE); }
        else   { card(c, cx, 52, 36, 46, C_WHITE); lock(c, cx, 100, 20, C_WHITE); }
        break;

    case SC_WIFI_CONNECTING:
        waves(c, cx, L ? 62 : 90, 0, 5, s->anim + 1, C_BLUE, C_GREY);
        break;

    case SC_WIFI_FAILED:
        if (L) { waves(c, 46, 62, 0, 4, 3, C_WHITE, C_WHITE); cross(c, 112, 40, 14, 6, C_RED); }
        else   { waves(c, cx, 70, 0, 4, 3, C_WHITE, C_WHITE); cross(c, cx, 122, 14, 6, C_RED); }
        break;

    case SC_IDENTIFY:
        if (s->anim == 0) {
            rect(c, 0, 0, W, H, stick);
            if (L) two_lines(c, s->stick, 20, 4, 4, C_BLACK, 0, 0); else two_lines(c, s->stick, 34, 4, 4, C_BLACK, 1, 14);
        } else {
            if (L) two_lines(c, s->stick, 20, 4, 4, stick, 0, 0); else two_lines(c, s->stick, 34, 4, 4, stick, 1, 14);
        }
        break;

    case SC_REFRESH:
        refresh_arrow(c, cx, cy, 26, C_WHITE);
        break;

    case SC_HOLD_PAIR:
        ring(c, cx, cy, 36, 5, s->ring, C_BLUE);
        waves(c, cx - 18, cy, 90, 4, 3, C_WHITE, C_WHITE);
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
           a->app_badge != b->app_badge || a->stick_rgb != b->stick_rgb || memcmp(a->stick, b->stick, sizeof a->stick) != 0;
}
