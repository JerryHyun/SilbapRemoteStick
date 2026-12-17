/* The renderer is pure: same scene = same pixels, every scene is a real picture, no two scenes look alike, and a
 * picture rendered in bands equals the picture rendered at once. */
#include "t.h"
#include "lcd_render.h"
#include "lcd_scene.h"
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

int main(void) {
    T_RUN(test_every_scene_draws);
    T_RUN(test_scenes_differ_without_colour);
    T_RUN(test_deterministic_and_banded);
    T_RUN(test_rotation_geometry);
    T_RUN(test_id_uses_stick_colour);
    T_RUN(test_code_fits);
    T_RUN(test_differs);
    T_DONE();
}
