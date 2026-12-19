/* lcd-mock: design proposals for two screens, drawn with the firmware's own primitives.
 *
 * NOT firmware: nothing here is compiled into the stick and lcd_scene.c selects none of it.  The file includes
 * main/lcd_render.c as text, so the proposals use the very same static helpers (waves, phone, bar, ring, text, the
 * font, the rotation mapping) and the pictures are pixel-true; "now" pictures go through lcd_render_band itself.
 * When the owner has picked one, move its mv_* function into draw_scene() and delete the others.
 *
 *   lcd_mock <outdir>     writes <outdir>/<name>_<id>_r<rot>.ppm (rot 0 landscape, 1 portrait)
 *   tools/lcd-preview/mock_sheet.py turns them into 6x PNGs and one labelled contact sheet.
 *
 * The two screens (owner, 2026-12-20):
 *   pair_*  the 5-minute pairing window is open (today SC_PAIR_OPEN: waves + m:ss, which reads as a clock)
 *   nobond_* idle while NO app is bonded (today the same picture as bonded idle: the bare ID)
 * A mock scene is an lcd_scene_t: stick, stick_rgb, rot, anim 0..2, ring 0..1000 = share of the window left.
 */
#include "../../main/lcd_render.c"

#include <stdlib.h>

/* ---- glyphs the proposals add (same stroke weights as the ones in lcd_render.c) ---- */

/* phone() with a dotted outline: "a phone that is not there yet". */
static void phone_dotted(const cv_t *c, int cx, int cy, int w, int h, uint16_t col) {
    int x = cx - w / 2, y = cy - h / 2, t = 2;
    for (int i = 0; i < w; i += 4) { rect(c, x + i, y, 2, t, col); rect(c, x + i, y + h - t, 2, t, col); }
    for (int j = 0; j < h; j += 4) { rect(c, x, y + j, t, 2, col); rect(c, x + w - t, y + j, t, 2, col); }
}

/* phone() struck through, the way SC_NO_CARD strikes the card (here in the phone's own colour: not an error). */
static void phone_off(const cv_t *c, int cx, int cy, int w, int h, uint16_t col) {
    phone(c, cx, cy, w, h, col);
    int r = h / 2 + 2;
    thick_line(c, cx - r * 3 / 4, cy + r, cx + r * 3 / 4, cy - r, 6, C_BLACK);     /* a gap, so the stroke reads */
    thick_line(c, cx - r * 3 / 4, cy + r, cx + r * 3 / 4, cy - r, 2, col);
}

static void chevron_down(const cv_t *c, int cx, int cy, int w, int t, uint16_t col) {
    thick_line(c, cx - w, cy - w / 2, cx, cy + w / 2, t, col);
    thick_line(c, cx, cy + w / 2, cx + w, cy - w / 2, t, col);
}

/* "Hold the button": the mirror of SC_RELEASE_RESET's let-go icon (chevrons pointing DOWN onto the dot), with the
 * blue ring SC_HOLD_PAIR fills while the button is held drawn around the dot, three quarters full.  Box: 2r+1 wide,
 * from cy - r - 18 to cy + r. */
static void hold_hint(const cv_t *c, int cx, int cy, int r, uint16_t col) {
    sector(c, cx, cy, r, r - 3, 0, 360, C_GREY);
    sector(c, cx, cy, r, r - 3, 0, 270, C_BLUE);
    disc(c, cx, cy, r - 6, col);
    chevron_down(c, cx, cy - r - 14, 6, 3, col);
    chevron_down(c, cx, cy - r - 7, 6, 3, col);
}

static void vdots(const cv_t *c, int x, int y, int step, int r, int lit, uint16_t on) {
    for (int i = 0; i < 3; i++) disc(c, x, y + i * step, r, i == lit ? on : C_GREY);
}

static void id_line(const cv_t *c, int cx, int cy, const char *id, int sx, int sy, uint16_t col) {
    text_c(c, cx, cy - CAP_H * sy / 2, id, sx, sy, col);
}

/* ---- pairing window open ---- */

/* A: one sentence, read in the order it happens: this stick (its ID) -> radio -> a phone; the time left is the
 * thin line SC_CODE already uses. */
static void mv_pair_a(const cv_t *c, const lcd_scene_t *s, uint16_t stick) {
    int L = c->lw > c->lh, cx = c->lw / 2;
    if (L) {
        text(c, 3, 16, s->stick, 3, 3, stick);
        waves(c, 92, 31, 90, 4, s->anim + 1, C_BLUE, C_GREY);
        phone(c, 140, 31, 26, 46, C_WHITE);
        bar(c, 10, 67, 140, 8, s->ring, C_BLUE);
    } else {
        id_line(c, cx, 22, s->stick, 2, 4, stick);
        waves(c, cx, 50, 180, 4, s->anim + 1, C_BLUE, C_GREY);
        phone(c, cx, 110, 26, 46, C_WHITE);
        bar(c, 8, 146, 64, 8, s->ring, C_BLUE);
    }
}

/* B: the blue ring of SC_HOLD_PAIR stays and drains over the 5 minutes; inside it radio -> phone; the ID beside. */
static void mv_pair_b(const cv_t *c, const lcd_scene_t *s, uint16_t stick) {
    int L = c->lw > c->lh, cx = c->lw / 2;
    int rx = L ? 40 : cx, ry = L ? 40 : 40;
    ring(c, rx, ry, 36, 5, s->ring, C_BLUE);
    waves(c, rx - 22, ry, 90, 3, s->anim + 1, C_BLUE, C_GREY);
    phone(c, rx + 12, ry, 18, 32, C_WHITE);
    if (L) id_line(c, 119, 40, s->stick, 2, 4, stick);
    else   two_lines(c, s->stick, 88, 3, 3, stick, 1, 8);
}

/* C: the idle picture stays (the big ID where it always is) and the pairing is a badge: a phone at the badge place
 * with dots walking towards it, and the time line underneath. */
static void mv_pair_c(const cv_t *c, const lcd_scene_t *s, uint16_t stick) {
    int L = c->lw > c->lh, cx = c->lw / 2;
    if (L) {
        text(c, 4, 12, s->stick, 3, 4, stick);
        dots(c, 99, 32, 10, 3, s->anim, C_BLUE);
        phone(c, 144, 32, 20, 36, C_WHITE);
        bar(c, 10, 67, 140, 8, s->ring, C_BLUE);
    } else {
        phone(c, cx, 20, 20, 36, C_WHITE);
        vdots(c, cx, 66, -10, 3, s->anim, C_BLUE);
        two_lines(c, s->stick, 76, 3, 3, stick, 1, 6);
        bar(c, 8, 146, 64, 8, s->ring, C_BLUE);
    }
}

/* ---- idle, no app bonded ---- */

/* A: today's idle with a struck-through phone where SC_IDLE_APP has its phone badge. */
static void mv_nobond_a(const cv_t *c, const lcd_scene_t *s, uint16_t stick) {
    int L = c->lw > c->lh, cx = c->lw / 2;
    if (L) { text(c, 4, 20, s->stick, 4, 4, stick); phone_off(c, 139, 40, 22, 40, C_WHITE); }
    else   { two_lines(c, s->stick, 60, 4, 4, stick, 1, 14); phone_off(c, cx, 26, 22, 40, C_WHITE); }
}

/* B: the ID and the "hold the button" glyph: what to do, not what is missing. */
static void mv_nobond_b(const cv_t *c, const lcd_scene_t *s, uint16_t stick) {
    int L = c->lw > c->lh, cx = c->lw / 2;
    if (L) { text(c, 4, 20, s->stick, 4, 4, stick); hold_hint(c, 138, 52, 15, C_WHITE); }
    else   { two_lines(c, s->stick, 8, 4, 4, stick, 1, 14); hold_hint(c, cx, 140, 15, C_WHITE); }
}

/* C: the ID on top and a small instruction row under it: hold the button -> a phone (dotted: not there yet). */
static void mv_nobond_c(const cv_t *c, const lcd_scene_t *s, uint16_t stick) {
    int L = c->lw > c->lh, cx = c->lw / 2;
    if (L) {
        id_line(c, cx, 18, s->stick, 3, 3, stick);
        hold_hint(c, 48, 66, 11, C_WHITE);
        for (int i = 0; i < 3; i++) disc(c, 72 + i * 9, 62, 2, C_WHITE);
        phone_dotted(c, 114, 60, 18, 32, C_WHITE);
    } else {
        two_lines(c, s->stick, 4, 4, 4, stick, 1, 12);
        hold_hint(c, 18, 144, 11, C_WHITE);
        for (int i = 0; i < 3; i++) disc(c, 36 + i * 7, 140, 2, C_WHITE);
        phone_dotted(c, 66, 138, 18, 32, C_WHITE);
    }
}

typedef void (*mv_fn)(const cv_t *, const lcd_scene_t *, uint16_t);
typedef struct { const char *name; mv_fn fn; uint8_t now_id; int moves; } mock_t;

/* fn NULL = today's firmware picture (now_id) through lcd_render_band. */
static const mock_t MOCKS[] = {
    { "now_pair", NULL, SC_PAIR_OPEN, 1 }, { "now_idle", NULL, SC_IDLE, 0 }, { "now_idle_app", NULL, SC_IDLE_APP, 0 },
    { "pair_a", mv_pair_a, 0, 1 }, { "pair_b", mv_pair_b, 0, 1 }, { "pair_c", mv_pair_c, 0, 1 },
    { "nobond_a", mv_nobond_a, 0, 0 }, { "nobond_b", mv_nobond_b, 0, 0 }, { "nobond_c", mv_nobond_c, 0, 0 },
};

static void mock_render(const mock_t *m, const lcd_scene_t *s, uint16_t *px) {
    if (!m->fn) { lcd_render_band(s, 0, px, 0, LCD_PANEL_H); return; }
    for (int i = 0; i < LCD_PANEL_W * LCD_PANEL_H; i++) px[i] = C_BLACK;
    cv_t c = { px, 0, LCD_PANEL_H, s->rot & 3, 0, 0 };
    c.lw = (c.rot & 1) ? LCD_PANEL_H : LCD_PANEL_W;
    c.lh = (c.rot & 1) ? LCD_PANEL_W : LCD_PANEL_H;
    m->fn(&c, s, lcd_rgb565(s->stick_rgb));
}

static void write_ppm(const char *path, const uint16_t *px) {
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); exit(1); }
    fprintf(f, "P6\n%d %d\n255\n", LCD_PANEL_W, LCD_PANEL_H);
    for (int i = 0; i < LCD_PANEL_W * LCD_PANEL_H; i++) {
        unsigned v = px[i];
        unsigned r = (v >> 11) & 31, g = (v >> 5) & 63, b = v & 31;
        fputc((int)((r << 3) | (r >> 2)), f); fputc((int)((g << 2) | (g >> 4)), f); fputc((int)((b << 3) | (b >> 2)), f);
    }
    fclose(f);
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: lcd_mock <outdir>\n"); return 2; }
    static uint16_t px[LCD_PANEL_W * LCD_PANEL_H];
    /* the widest ID the alphabet allows, and an ordinary one; colours from stick_id.c's palette */
    static const struct { const char *id; uint32_t rgb; } IDS[] = { { "WW8M", 0x00ACC1 }, { "R2W9", 0xFB8C00 } };
    /* three moments of the window: (share left, animation step) */
    static const struct { const char *tag; uint16_t ring; uint8_t anim; } T[] = { { "t100", 1000, 0 }, { "t40", 400, 1 }, { "t05", 50, 2 } };
    int n = 0;
    for (unsigned i = 0; i < sizeof MOCKS / sizeof MOCKS[0]; i++) {
        const mock_t *m = &MOCKS[i];
        for (unsigned k = 0; k < 2; k++) {
            for (unsigned t = 0; t < (m->moves ? 3u : 1u); t++) {
                for (int rot = 0; rot < 2; rot++) {
                    lcd_scene_t s;
                    memset(&s, 0, sizeof s);
                    s.id = m->now_id; s.rot = (uint8_t)rot;
                    strcpy(s.stick, IDS[k].id); s.stick_rgb = IDS[k].rgb;
                    s.app_badge = m->now_id == SC_IDLE_APP;
                    if (m->moves) { s.ring = T[t].ring; s.anim = T[t].anim; s.value = 300u * T[t].ring / 1000u; }
                    mock_render(m, &s, px);
                    char path[512];
                    snprintf(path, sizeof path, "%s/%s_%s_%s_r%d.ppm", argv[1], m->name, IDS[k].id, m->moves ? T[t].tag : "still", rot);
                    write_ppm(path, px);
                    n++;
                }
            }
        }
    }
    printf("%d pictures; WW8M is %d px wide at scale 2, %d at 3, %d at 4\n", n, text_w("WW8M", 2), text_w("WW8M", 3), text_w("WW8M", 4));
    return 0;
}
