/* lcd-screens: the whole proposed screen set (owner, 2026-12-20: "the screen should show the name to pick, not a clock"),
 * drawn with the firmware's own primitives next to today's pictures.
 *
 * NOT firmware: nothing here is compiled into the stick.  Like lcd_mock.c it includes main/lcd_render.c as text, so the
 * proposals use the very same helpers and font and are pixel-true; "c-" pictures go through lcd_render_band itself.
 *
 *   lcd_screens <outdir>    writes <outdir>/c-<scene>.ppm (today) and <outdir>/p-<scene>.ppm (proposed), 160x80
 *   tools/lcd-preview/screens_sheet.py turns them into PNGs (1x and 4x) and the two owner sheets.
 *
 * Screen grammar of the proposal (landscape 160x80):
 *   top strip    y 0..13   status icons on the idle screens (link, Wi-Fi, card), or the one small label of a task screen
 *   centre       y 16..63  the one thing to read or do
 *   bottom line  y 72..75  time left or progress, always the same 4 px line in the accent blue
 * Colours: accent blue #698AC8 (link, time, progress), amber (needs the person), red (failed / error), green (done),
 * white (icons and figures), grey (off / track).  The ID keeps the stick's own colour: it is the stick's identity,
 * the app paints the same colour beside the name. */
#include "../../main/lcd_render.c"

#include <stdlib.h>

#define C_ACC RGB(0x69, 0x8A, 0xC8)   /* the app's one blue */
#define C_DIM RGB(40, 40, 40)         /* the track under a line */

/* ---- glyphs the proposal adds (stroke weights as in lcd_render.c) ---- */

/* The Bluetooth rune, h tall, centred on (cx, cy). */
static void bt_rune(const cv_t *c, int cx, int cy, int h, int t, uint16_t col) {
    int top = cy - h / 2, bot = cy + h / 2, q = h / 4, x0 = cx - h / 8;
    thick_line(c, x0, top, x0, bot, t, col);
    thick_line(c, x0, top, x0 + q, cy - q, t, col);
    thick_line(c, x0 + q, cy - q, x0 - q, cy + q, t, col);
    thick_line(c, x0, bot, x0 + q, cy + q, t, col);
    thick_line(c, x0 + q, cy + q, x0 - q, cy - q, t, col);
}

/* A small SD card for the status strip: outline with the cut corner, w x h, top-left (x, y). */
static void card_s(const cv_t *c, int x, int y, int w, int h, uint16_t col) {
    int ch = w / 3;
    rect(c, x, y, 2, h, col);
    rect(c, x, y + h - 2, w, 2, col);
    rect(c, x + w - 2, y + ch, 2, h - ch, col);
    rect(c, x, y, w - ch, 2, col);
    thick_line(c, x + w - ch, y, x + w - 1, y + ch, 2, col);
}

/* A small Wi-Fi fan for the status strip: dot at the bottom centre (cx, by), three arcs. */
static void wifi_s(const cv_t *c, int cx, int by, uint16_t col) {
    disc(c, cx, by - 1, 1, col);
    for (int i = 0; i < 3; i++) {
        int ro = 4 + i * 4;
        sector(c, cx, by, ro, ro - 2, 360 - 45, 360 + 45, col);
    }
}

/* The time / progress line of the bottom zone: grey track, blue share. */
static void line_bottom(const cv_t *c, int perm, uint16_t col) {
    rect(c, 8, 72, 144, 4, C_DIM);
    if (perm > 0) rect(c, 8, 72, 144 * (perm > 1000 ? 1000 : perm) / 1000, 4, col);
}

/* "Hold the button": the button (a dot) inside the blue ring that fills while it is held (SC_HOLD_PAIR's own ring),
 * drawn three quarters full, and two chevrons pressing down on it. */
static void hold_glyph(const cv_t *c, int cx, int cy, int r, uint16_t col) {
    sector(c, cx, cy, r, r - 3, 0, 360, C_GREY);
    sector(c, cx, cy, r, r - 3, 0, 270, C_ACC);
    disc(c, cx, cy, r - 6, col);
}

/* A small phone for the status strip: outline with a thick chin (phone() reads as a box at this size). */
static void phone_s(const cv_t *c, int x, int y, int w, int h, uint16_t col) {
    rect(c, x, y, w, 2, col);
    rect(c, x, y, 2, h, col);
    rect(c, x + w - 2, y, 2, h, col);
    rect(c, x, y + h - 4, w, 4, col);
    rect(c, x + w / 2 - 1, y + h - 3, 2, 2, C_BLACK);
}

static void arrow_right(const cv_t *c, int x, int cy, int w, uint16_t col) {
    rect(c, x, cy - 1, w - 5, 3, col);
    tri_fill(c, x + w - 6, cy - 5, x + w - 6, cy + 5, x + w, cy, col);
}

/* The status strip of the idle screens, right-aligned: [phone] [Wi-Fi] [card]. */
typedef struct { int link; int wifi; int card; } strip_t;   /* link: 0 none, 1 app connected; wifi: 0 off, 1 on;
                                                             * card: 0 ok, 1 problem (amber) */
static void strip(const cv_t *c, strip_t st) {
    int x = 150;
    card_s(c, x, 1, 9, 12, st.card ? C_AMBER : C_WHITE);
    x -= 16;
    if (st.wifi) { wifi_s(c, x + 4, 13, C_WHITE); x -= 18; }
    if (st.link) phone_s(c, x, 0, 9, 14, C_WHITE);
}

static void text_cc(const cv_t *c, int cx, int y, const char *s, int sx, int sy, uint16_t col) { text_c(c, cx, y, s, sx, sy, col); }

/* ---- proposed scenes ---- */

typedef struct { const lcd_scene_t *s; uint16_t stick; } ctx_t;

/* Pairing window, B (recommended): what the chooser lists, as the stick can write it: the product name small, the
 * ID big; the Bluetooth rune says which list; the time left is only the bottom line. */
static void p_pair_b(const cv_t *c, const ctx_t *x) {
    const char *nm = "HOOPLOOP STICK";
    int tw = text_w(nm, 1), w = 9 + 5 + tw, x0 = 80 - w / 2;
    bt_rune(c, x0 + 4, 8, 12, 2, C_ACC);
    text(c, x0 + 14, 3, nm, 1, 1, C_WHITE);
    text_cc(c, 80, 22, x->s->stick, 4, 4, x->stick);
    line_bottom(c, x->s->ring, C_ACC);
}

/* Pairing window, A: the rune big, the ID big, nothing else. */
static void p_pair_a(const cv_t *c, const ctx_t *x) {
    int pulse = x->s->anim;   /* the rune breathes: blue, lighter, blue */
    bt_rune(c, 22, 38, 40, 4, pulse == 1 ? C_WHITE : C_ACC);
    text(c, 44, 18, x->s->stick, 4, 4, x->stick);
    line_bottom(c, x->s->ring, C_ACC);
}

/* Pairing window, C: a picture sentence, this stick -> radio -> a phone. */
static void p_pair_c(const cv_t *c, const ctx_t *x) {
    text(c, 4, 19, x->s->stick, 3, 3, x->stick);
    waves(c, 98, 34, 90, 3, x->s->anim + 1, C_ACC, C_GREY);
    phone(c, 144, 34, 22, 40, C_WHITE);
    line_bottom(c, x->s->ring, C_ACC);
}

/* Code: the six digits stay as they are; the ID small beside the lock so the person can see it is the same stick. */
static void p_code(const cv_t *c, const ctx_t *x) {
    lcd_code_layout_t cl;
    char g1[4], g2[4];
    lcd_code_layout(x->s, &cl);
    code_groups(x->s, g1, g2);
    int tw = text_w(x->s->stick, 1), w = 12 + 5 + tw, x0 = 80 - w / 2;
    lock(c, x0 + 6, 1, 12, C_WHITE);
    text(c, x0 + 17, 3, x->s->stick, 1, 1, x->stick);
    text(c, cl.grp[0].x, 22, g1, CODE_SX, CODE_SY, C_WHITE);
    text(c, cl.grp[1].x, 22, g2, CODE_SX, CODE_SY, C_WHITE);
    line_bottom(c, x->s->ring, C_ACC);
}

/* Idle, bonded: the ID big, the status strip; with an app connected the phone joins the strip. */
static void p_idle(const cv_t *c, const ctx_t *x) {
    strip(c, (strip_t){ x->s->app_badge, 0, 0 });
    text_cc(c, 80, 24, x->s->stick, 4, 4, x->stick);
}
static void p_idle_wifi(const cv_t *c, const ctx_t *x) {
    strip(c, (strip_t){ 1, 1, 0 });
    text_cc(c, 80, 24, x->s->stick, 4, 4, x->stick);
}

/* Idle, no app bonded (window closed), A (recommended): the ID, and under it how to start: hold -> Bluetooth. */
static void p_nobond_a(const cv_t *c, const ctx_t *x) {
    text_cc(c, 80, 6, x->s->stick, 3, 3, x->stick);
    int y = 58;
    hold_glyph(c, 56, y, 11, C_WHITE);
    arrow_right(c, 72, y, 16, C_WHITE);
    bt_rune(c, 102, y, 20, 3, C_ACC);
}

/* B: today's idle with a grey Bluetooth rune in the strip: says "nothing paired" but not what to do. */
static void p_nobond_b(const cv_t *c, const ctx_t *x) {
    card_s(c, 150, 1, 9, 12, C_WHITE);
    bt_rune(c, 138, 7, 12, 2, C_GREY);
    thick_line(c, 131, 13, 145, 1, 2, C_GREY);
    text_cc(c, 80, 24, x->s->stick, 4, 4, x->stick);
}

/* C: the idle ID and a full-screen hint take turns (4 s ID, 2 s hint); this is the hint frame. */
static void p_nobond_c(const cv_t *c, const ctx_t *x) {
    (void)x;
    hold_glyph(c, 40, 40, 22, C_WHITE);
    arrow_right(c, 70, 40, 20, C_WHITE);
    bt_rune(c, 116, 40, 40, 4, C_ACC);
}

/* Hold to pair: the ring fills around the rune (the same rune as the window), not around waves. */
static void p_hold_pair(const cv_t *c, const ctx_t *x) {
    ring(c, 80, 40, 36, 5, x->s->ring, C_ACC);
    bt_rune(c, 80, 40, 36, 4, C_WHITE);
}

/* Receiving: card + arrow, the percent, the bottom line in the accent blue (progress, not a warning). */
static void p_receiving(const cv_t *c, const ctx_t *x) {
    char b[8];
    snprintf(b, sizeof b, "%u", (unsigned)x->s->value);
    card(c, 28, 34, 32, 42, C_WHITE);
    arrow_down(c, 28, 26, 22, C_WHITE);
    text_cc(c, 106, 16, b, 4, 4, C_WHITE);
    line_bottom(c, x->s->ring, C_ACC);
}

/* Formatting: card + moving dots in blue; the warning triangle goes (the person asked for it: it is not a problem). */
static void p_preparing(const cv_t *c, const ctx_t *x) {
    card(c, 52, 38, 36, 46, C_WHITE);
    dots(c, 92, 38, 14, 4, x->s->anim, C_ACC);
}

/* Wi-Fi joined: a new 1.5 s notice, waves + check, then the Wi-Fi icon stays in the idle strip. */
static void p_wifi_ok(const cv_t *c, const ctx_t *x) {
    (void)x;
    waves(c, 56, 62, 0, 4, 3, C_WHITE, C_WHITE);
    disc(c, 116, 40, 20, C_GREEN);
    check(c, 116, 40, 20, 5, C_WHITE);
}

/* Wi-Fi connecting in the accent blue (today's picture, the colour moved to the one blue). */
static void p_wifi_connecting(const cv_t *c, const ctx_t *x) { waves(c, 80, 62, 0, 5, x->s->anim + 1, C_ACC, C_GREY); }

/* Unchanged pictures go through the firmware renderer: the proposal keeps them. */

typedef void (*pfn)(const cv_t *, const ctx_t *);
typedef struct {
    const char *name;
    uint8_t now_id;      /* today's scene for c-<name>; SC_COUNT = no current picture */
    pfn fn;              /* the proposal; NULL = the firmware's picture is kept (p- drawn by lcd_render_band) */
    uint8_t p_id;        /* when fn is NULL: the scene the proposal draws */
    uint32_t value;
    uint16_t ring;
    uint8_t anim, badge;
} screen_t;

static const screen_t SCREENS[] = {
    { "boot", SC_BOOT, NULL, SC_BOOT, 0, 0, 1, 0 },
    { "pair", SC_PAIR_OPEN, p_pair_b, 0, 292, 973, 1, 0 },
    { "pair-a", SC_COUNT, p_pair_a, 0, 292, 973, 0, 0 },
    { "pair-b", SC_COUNT, p_pair_b, 0, 292, 973, 1, 0 },
    { "pair-c", SC_COUNT, p_pair_c, 0, 292, 973, 1, 0 },
    { "pair-late", SC_PAIR_OPEN, p_pair_b, 0, 38, 127, 2, 0 },
    { "code", SC_CODE, p_code, 0, 482913, 700, 0, 0 },
    { "wrong-code", SC_WRONG_CODE, NULL, SC_WRONG_CODE, 0, 0, 0, 0 },
    { "connected", SC_CONNECTED, NULL, SC_CONNECTED, 0, 0, 0, 0 },
    { "idle", SC_IDLE, p_idle, 0, 0, 0, 0, 0 },
    { "idle-app", SC_IDLE_APP, p_idle, 0, 0, 0, 0, 1 },
    { "idle-wifi", SC_IDLE_APP, p_idle_wifi, 0, 0, 0, 0, 1 },
    { "nobond", SC_IDLE, p_nobond_a, 0, 0, 0, 0, 0 },
    { "nobond-a", SC_COUNT, p_nobond_a, 0, 0, 0, 0, 0 },
    { "nobond-b", SC_COUNT, p_nobond_b, 0, 0, 0, 0, 0 },
    { "nobond-c", SC_COUNT, p_nobond_c, 0, 0, 0, 0, 0 },
    { "hold-pair", SC_HOLD_PAIR, p_hold_pair, 0, 0, 600, 0, 0 },
    { "receiving", SC_RECEIVING, p_receiving, 0, 64, 640, 0, 0 },
    { "done", SC_DONE, NULL, SC_DONE, 0, 0, 0, 0 },
    { "failed", SC_FAILED, NULL, SC_FAILED, 0, 0, 0, 0 },
    { "busy-disk", SC_BUSY_DISK, NULL, SC_BUSY_DISK, 0, 0, 1, 0 },
    { "no-card", SC_NO_CARD, NULL, SC_NO_CARD, 0, 0, 0, 0 },
    { "card-unreadable", SC_CARD_UNREADABLE, NULL, SC_CARD_UNREADABLE, 0, 0, 0, 0 },
    { "card-readonly", SC_CARD_READONLY, NULL, SC_CARD_READONLY, 0, 0, 0, 0 },
    { "preparing", SC_PREPARING, p_preparing, 0, 0, 0, 1, 0 },
    { "wifi-connecting", SC_WIFI_CONNECTING, p_wifi_connecting, 0, 0, 0, 1, 0 },
    { "wifi-ok", SC_COUNT, p_wifi_ok, 0, 0, 0, 0, 0 },
    { "wifi-failed", SC_WIFI_FAILED, NULL, SC_WIFI_FAILED, 0, 0, 0, 0 },
    { "hold-reset", SC_HOLD_RESET, NULL, SC_HOLD_RESET, 4, 430, 0, 0 },
    { "error", SC_ERROR, NULL, SC_ERROR, 1, 0, 0, 0 },
};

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
    if (argc < 2) { fprintf(stderr, "usage: lcd_screens <outdir>\n"); return 2; }
    static uint16_t px[LCD_PANEL_W * LCD_PANEL_H];
    const char *id = argc > 2 ? argv[2] : "WW8M";          /* the widest ID the alphabet allows */
    uint32_t rgb = argc > 3 ? (uint32_t)strtoul(argv[3], NULL, 16) : 0x00ACC1;
    int n = 0;
    for (unsigned i = 0; i < sizeof SCREENS / sizeof SCREENS[0]; i++) {
        const screen_t *m = &SCREENS[i];
        lcd_scene_t s;
        memset(&s, 0, sizeof s);
        strcpy(s.stick, id);
        s.stick_rgb = rgb;
        s.value = m->value; s.ring = m->ring; s.anim = m->anim; s.app_badge = m->badge;
        char path[512];
        if (m->now_id != SC_COUNT) {                       /* today: the firmware renderer, today's inputs */
            s.id = m->now_id;
            lcd_render_band(&s, 0, px, 0, LCD_PANEL_H);
            snprintf(path, sizeof path, "%s/c-%s.ppm", argv[1], m->name);
            write_ppm(path, px);
            n++;
        }
        if (m->fn) {
            for (int k = 0; k < LCD_PANEL_W * LCD_PANEL_H; k++) px[k] = C_BLACK;
            cv_t c = { px, 0, LCD_PANEL_H, 0, LCD_PANEL_W, LCD_PANEL_H };
            ctx_t x = { &s, lcd_rgb565(rgb) };
            m->fn(&c, &x);
        } else {
            s.id = m->p_id;
            lcd_render_band(&s, 0, px, 0, LCD_PANEL_H);
        }
        snprintf(path, sizeof path, "%s/p-%s.ppm", argv[1], m->name);
        write_ppm(path, px);
        n++;
    }
    printf("%d pictures; HOOPLOOP STICK is %d px at scale 1; %s is %d px at 3, %d at 4\n", n, text_w("HOOPLOOP STICK", 1), id,
           text_w(id, 3), text_w(id, 4));
    return 0;
}
