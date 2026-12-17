/* The renderer is pure: same scene = same pixels, every scene is a real picture, no two scenes look alike, and a
 * picture rendered in bands equals the picture rendered at once. */
#include "t.h"
#include "lcd_render.h"
#include "lcd_scene.h"
#include "font_lookup.h"
#include <stdlib.h>
#include <string.h>

#define NPIX (LCD_PANEL_W * LCD_PANEL_H)

static lcd_scene_t scene(int id, int rot) {
    lcd_scene_t s;
    memset(&s, 0, sizeof s);
    s.id = (uint8_t)id; s.rot = (uint8_t)rot;
    strcpy(s.stick, "R2W9"); s.stick_rgb = 0x00B0C8;
    s.value = id == SC_CODE ? 482913 : id == SC_PAIR_OPEN ? 299 : id == SC_RECEIVING ? 37 : id == SC_HOLD_RESET ? 4 : id == SC_ERROR ? 1 : 0;
    s.ring = 600;
    s.app_badge = id == SC_IDLE_APP;
    return s;
}

static unsigned ink(const uint16_t *px) { unsigned n = 0; for (int i = 0; i < NPIX; i++) n += px[i] != 0; return n; }

static uint16_t *render(const lcd_scene_t *s) {
    uint16_t *px = malloc(NPIX * sizeof *px);
    lcd_render_band(s, 0, px, 0, LCD_PANEL_H);
    return px;
}

static void test_every_scene_draws(void) {
    for (int rot = 0; rot < 4; rot++) {
        for (int id = 0; id < SC_COUNT; id++) {
            lcd_scene_t s = scene(id, rot);
            uint16_t *px = render(&s);
            unsigned n = ink(px);
            T_CHECK(n > 150);                       /* not blank */
            T_CHECK(n < NPIX * 85 / 100 || id == SC_IDENTIFY);
            free(px);
        }
    }
}

/* Greyscale of a pixel, to check the pictures differ in SHAPE, not only in colour. */
static int luma(uint16_t v) {
    int r = (v >> 11) & 31, g = (v >> 5) & 63, b = v & 31;
    return (299 * (r << 3) + 587 * (g << 2) + 114 * (b << 3)) / 1000;
}

static int shape_distance(const uint16_t *a, const uint16_t *b) {
    int d = 0;
    for (int i = 0; i < NPIX; i++) {
        int la = luma(a[i]) > 40, lb = luma(b[i]) > 40;     /* lit or dark in greyscale */
        d += la != lb;
    }
    return d;
}

/* No two scenes look the same in greyscale: the stick is read from arm's length, and colour is only a helper. */
static void test_scenes_differ_without_colour(void) {
    uint16_t *px[SC_COUNT];
    for (int id = 0; id < SC_COUNT; id++) { lcd_scene_t s = scene(id, 0); px[id] = render(&s); }
    for (int a = 0; a < SC_COUNT; a++)
        for (int b = a + 1; b < SC_COUNT; b++) {
            int d = shape_distance(px[a], px[b]);
            int need = (a == SC_IDLE && b == SC_IDLE_APP) ? 120 : 250;   /* the badge is the whole difference */
            if (d < need) printf("scenes %d and %d differ by only %d pixels\n", a, b, d);
            T_CHECK(d >= need);
        }
    for (int id = 0; id < SC_COUNT; id++) free(px[id]);
}

static void test_deterministic_and_banded(void) {
    for (int rot = 0; rot < 4; rot++) {
        for (int id = 0; id < SC_COUNT; id++) {
            lcd_scene_t s = scene(id, rot);
            uint16_t *a = render(&s), *b = render(&s);
            T_CHECK(memcmp(a, b, NPIX * sizeof *a) == 0);
            uint16_t *banded = malloc(NPIX * sizeof *banded), *tmp = malloc(20 * LCD_PANEL_W * sizeof *tmp);
            for (int row = 0; row < LCD_PANEL_H; row += 20) {
                lcd_render_band(&s, 0, tmp, row, 20);
                memcpy(banded + row * LCD_PANEL_W, tmp, 20 * LCD_PANEL_W * sizeof *tmp);
            }
            T_CHECK(memcmp(a, banded, NPIX * sizeof *a) == 0);     /* the firmware draws in bands: same picture */
            free(a); free(b); free(banded); free(tmp);
        }
    }
}

/* rot 2 is the landscape picture turned half way round. */
static void test_rotation_geometry(void) {
    lcd_scene_t s0 = scene(SC_IDLE, 0), s2 = scene(SC_IDLE, 2);
    uint16_t *a = render(&s0), *b = render(&s2);
    int same = 1;
    for (int y = 0; y < LCD_PANEL_H; y++)
        for (int x = 0; x < LCD_PANEL_W; x++)
            if (a[y * LCD_PANEL_W + x] != b[(LCD_PANEL_H - 1 - y) * LCD_PANEL_W + (LCD_PANEL_W - 1 - x)]) same = 0;
    T_CHECK(same);
    free(a); free(b);
}

/* The ID is drawn in the stick's colour: the idle picture contains that exact colour and no other hue. */
static void test_id_uses_stick_colour(void) {
    lcd_scene_t s = scene(SC_IDLE, 0);
    uint16_t *px = render(&s);
    uint16_t want = lcd_rgb565(0x00B0C8);
    unsigned n = 0, other = 0;
    for (int i = 0; i < NPIX; i++) { if (px[i] == want) n++; else if (px[i]) other++; }
    T_CHECK(n > 400);
    T_EQ_INT(other, 0);
    free(px);
}

/* No pixel is drawn outside the animation-free area guard: the code digits stay inside the panel in both
 * orientations (a clipped glyph would show as ink on the very edge columns of the picture). */
static void test_code_fits(void) {
    for (int rot = 0; rot < 4; rot++) {
        lcd_scene_t s = scene(SC_CODE, rot);
        s.value = 888888;                                   /* the widest digits */
        uint16_t *px = render(&s);
        unsigned edge = 0;
        for (int y = 0; y < LCD_PANEL_H; y++)
            for (int x = 0; x < LCD_PANEL_W; x++)
                if ((x < 2 || x >= LCD_PANEL_W - 2 || y < 1 || y >= LCD_PANEL_H - 1) && px[y * LCD_PANEL_W + x]) edge++;
        T_EQ_INT(edge, 0);
        free(px);
    }
}

static void test_differs(void) {
    lcd_scene_t a = scene(SC_RECEIVING, 0), b = a;
    T_CHECK(!lcd_render_differs(&a, &b));
    b.age_ms = 500;                                         /* the LED's clock: not a visible change */
    T_CHECK(!lcd_render_differs(&a, &b));
    b.value = 38;
    T_CHECK(lcd_render_differs(&a, &b));
}

/* ---- SC_CODE layout: the padlock must stay clear of the digits (hardware review: it touched them) ---- */

#define CODE_CLEAR 4   /* px of empty space the padlock keeps from the digits, on the axis that separates them */

static int box_gap(lcd_box_t a, lcd_box_t b) {            /* empty pixels between two boxes; <0: they overlap */
    int gx = a.x > b.x ? a.x - (b.x + b.w) : b.x - (a.x + a.w);
    int gy = a.y > b.y ? a.y - (b.y + b.h) : b.y - (a.y + a.h);
    return gx > gy ? gx : gy;
}
static int in_box(lcd_box_t b, int x, int y) { return x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h; }
/* The panel pixel of logical (x, y), the inverse of what lcd_render.c does. */
static void to_panel(int rot, int x, int y, int *px, int *py) {
    switch (rot) {
    case 1: *px = LCD_PANEL_W - 1 - y; *py = x; break;
    case 2: *px = LCD_PANEL_W - 1 - x; *py = LCD_PANEL_H - 1 - y; break;
    case 3: *px = y; *py = LCD_PANEL_H - 1 - x; break;
    default: *px = x; *py = y; break;
    }
}

static void test_code_lock_clear_of_digits(void) {
    static const unsigned codes[] = { 482913, 0, 111111, 808080, 999999, 123456 };
    for (int rot = 0; rot < 4; rot++)
        for (unsigned k = 0; k < sizeof codes / sizeof *codes; k++) {
            lcd_scene_t s = scene(SC_CODE, rot);
            s.value = codes[k];
            lcd_code_layout_t cl;
            lcd_code_layout(&s, &cl);
            int lw = (rot & 1) ? LCD_PANEL_H : LCD_PANEL_W, lh = (rot & 1) ? LCD_PANEL_W : LCD_PANEL_H;
            lcd_box_t all[4] = { cl.lock, cl.grp[0], cl.grp[1], cl.bar };
            for (int i = 0; i < 4; i++)
                T_CHECK(all[i].x >= 0 && all[i].y >= 0 && all[i].x + all[i].w <= lw && all[i].y + all[i].h <= lh);
            for (int g = 0; g < 2; g++) {
                T_CHECK(box_gap(cl.lock, cl.grp[g]) >= CODE_CLEAR);      /* no intersection, and not crowding */
                T_CHECK(box_gap(cl.bar, cl.grp[g]) >= 2);
            }
            T_CHECK(box_gap(cl.grp[0], cl.grp[1]) >= 8);
            /* the boxes are the drawing: no lit pixel outside them, and the lock's and the digits' boxes hold ink */
            uint16_t *px = render(&s);
            int stray = 0, lock_ink = 0, dig_ink = 0;
            for (int y = 0; y < lh; y++)
                for (int x = 0; x < lw; x++) {
                    int ox, oy;
                    to_panel(rot, x, y, &ox, &oy);
                    if (!px[oy * LCD_PANEL_W + ox]) continue;
                    int in = 0;
                    for (int i = 0; i < 4; i++) in |= in_box(all[i], x, y);
                    stray += !in;
                    lock_ink += in_box(cl.lock, x, y);
                    dig_ink += in_box(cl.grp[0], x, y) || in_box(cl.grp[1], x, y);
                }
            T_EQ_INT(stray, 0);
            T_CHECK(lock_ink > 60);
            T_CHECK(dig_ink > 150);
            free(px);
        }
}

/* ---- numerals: a plain 0 (no slash, no dot) so a code or a percent reads at a glance ---- */

static void test_zero_is_plain(void) {
    int x0, x1, y0, y1;
    T_CHECK(font_has('0') && font_ink('0', &x0, &x1, &y0, &y1));
    const uint16_t *r = font_rows('0');
    /* centre region: every row between the first and last ink row except the outer one, every column strictly
     * inside the left and right strokes (the stroke columns are x0 and x1, the rounded corners are not centre) */
    int lit = 0;
    for (int row = y0 + 2; row <= y1 - 2; row++)
        for (int col = x0 + 1 + 1; col <= x1 - 1 - 1; col++)
            lit += (r[row] >> (15 - col)) & 1;
    T_EQ_INT(lit, 0);
    T_CHECK((x1 - x0 + 1) >= 6 && (y1 - y0 + 1) == 10);   /* and it is still a full-size numeral */
    /* the other digits keep their shapes: 8 has a waist, 6 and 9 have bowls, so they are not blank in the middle */
    int mid8 = 0;
    for (int col = 2; col <= 5; col++) mid8 += (font_rows('8')[y0 + 4] >> (15 - col)) & 1;
    T_CHECK(mid8 > 0);
    /* as drawn in the code scene: the first '0' of "000000" has an empty middle on the panel */
    lcd_scene_t s = scene(SC_CODE, 0);
    s.value = 0;
    lcd_code_layout_t cl;
    lcd_code_layout(&s, &cl);
    uint16_t *px = render(&s);
    int ink_mid = 0;
    for (int row = y0 + 2; row <= y1 - 2; row++)
        for (int col = x0 + 2; col <= x1 - 2; col++)
            for (int dy = 0; dy < 4; dy++)
                for (int dx = 0; dx < 3; dx++)
                    ink_mid += px[(cl.grp[0].y + (row - 4) * 4 + dy) * LCD_PANEL_W + cl.grp[0].x + (col - x0) * 3 + dx] != 0;
    T_EQ_INT(ink_mid, 0);
    free(px);
}

int main(void) {
    T_RUN(test_every_scene_draws);
    T_RUN(test_scenes_differ_without_colour);
    T_RUN(test_deterministic_and_banded);
    T_RUN(test_rotation_geometry);
    T_RUN(test_id_uses_stick_colour);
    T_RUN(test_code_fits);
    T_RUN(test_differs);
    T_RUN(test_code_lock_clear_of_digits);
    T_RUN(test_zero_is_plain);
    T_DONE();
}
