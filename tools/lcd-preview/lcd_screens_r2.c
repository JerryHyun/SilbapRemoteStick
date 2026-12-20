/* lcd-screens round 2 (owner, 2026-12-20): richer screens. The idle screens become a small status face, the name
 * reads "HoopLoop Stick" (lower case added to the font: gen_font_r2.py), the ID is one fixed colour (white) on every
 * stick.  Still a mockup: nothing here is compiled into the stick; it includes main/lcd_render.c as text and is
 * linked against the round-2 font table that gen_font_r2.py writes.
 *
 *   lcd_screens_r2 <outdir>   writes c-<scene>-r2.ppm (today, firmware renderer), p-<scene>-r2.ppm (proposed),
 *                             idle-<layout>-<state>-r2.ppm and the portrait ones (80x160)
 *
 * Grammar: at most one hero + two secondary lines + the status icons.  Landscape zones: top line y 2..14 (the name or
 * a label, status icons right), hero y 18..54, second line y 58..70, bottom line y 72..75 (time / progress). */
#include "../../main/lcd_render.c"

#include <stdlib.h>

#include "mock_glyphs.h"

#define ID_COL C_WHITE    /* one colour for every stick (owner): white reads best at arm's length on this panel */

static const char *ID = "WW8M";

/* ---- what the firmware would know (sample values) ---- */
typedef struct {
    int bond, app, wifi, bars;   /* any app bonded; an app connected now; Wi-Fi online; signal 0..4 */
    const char *files, *free;    /* files on the card (refresh count), free space */
} st_t;
static const st_t STATES[4] = {
    { 0, 0, 0, 0, "38", "12 GB" },   /* no bond */
    { 1, 0, 0, 0, "38", "12 GB" },   /* bonded, app away */
    { 1, 1, 0, 0, "38", "12 GB" },   /* app connected */
    { 1, 1, 1, 3, "38", "12 GB" },   /* app connected + Wi-Fi */
};
static const char *STATE_TAG[4] = { "nobond", "away", "app", "wifi" };

/* Status icons right-aligned ending at x_end, top y: [phone] [bars] [card].  Returns the left edge used. */
static int icons(const cv_t *c, int x_end, int y, const st_t *s) {
    int x = x_end - 9;
    card_s(c, x, y, 9, 12, C_WHITE);
    if (s->wifi) { x -= 15; bars(c, x, y + 12, s->bars, C_WHITE); }
    if (s->bond) { x -= 14; phone_s(c, x, y - 1, 9, 14, s->app ? C_WHITE : C_GREY); }
    return x;
}

/* "hold 2s -> Bluetooth", centred on cx, middle at cy (about 66 px wide). */
static void hint_row(const cv_t *c, int cx, int cy, int r) {
    int w2 = text_w("2s", 1), w = 2 * r + 3 + w2 + 4 + 12 + 4 + 10, x = cx - w / 2;
    hold_glyph(c, x + r, cy, r, C_WHITE);
    x += 2 * r + 3;
    text(c, x, cy - 5, "2s", 1, 1, C_WHITE);
    x += w2 + 4;
    arrow_right(c, x, cy, 12, C_SOFT);
    x += 16;
    bt_rune(c, x + 5, cy, 2 * r + 2, 2, C_ACC);
}

/* "doc 38   12 GB free", centred on cx, caps top at y. */
static void card_row(const cv_t *c, int cx, int y, const st_t *s) {
    int w1 = 9 + 3 + text_w(s->files, 1), w2 = text_w(s->free, 1) + 4 + text_w("free", 1), gap = 14, x = cx - (w1 + gap + w2) / 2;
    doc_s(c, x, y - 1, 9, 12, C_WHITE);
    text(c, x + 12, y, s->files, 1, 1, C_WHITE);
    x += w1 + gap;
    x += text(c, x, y, s->free, 1, 1, C_WHITE) + 4;
    text(c, x, y, "free", 1, 1, C_SOFT);
}

/* ---- idle, three layouts ---- */

/* A (recommended): name + icons on top, the ID the hero, one line under it: the card, or the hint when no bond. */
static void idle_a(const cv_t *c, const st_t *s) {
    text(c, 4, 2, "HoopLoop Stick", 1, 1, C_SOFT);
    icons(c, 157, 1, s);
    text_c(c, 80, 20, ID, 3, 3, ID_COL);
    if (!s->bond) hint_row(c, 80, 64, 8);
    else card_row(c, 80, 61, s);
}

/* B: two columns: who (name, ID, free space) on the left, a status list on the right. */
static void idle_b(const cv_t *c, const st_t *s) {
    text(c, 4, 4, "HoopLoop Stick", 1, 1, C_SOFT);
    text(c, 4, 24, ID, 3, 3, ID_COL);
    rect(c, 101, 4, 1, 72, C_DIM);
    if (!s->bond) {
        hold_glyph(c, 122, 20, 11, C_WHITE);
        text(c, 138, 15, "2s", 1, 1, C_WHITE);
        arrow_down(c, 122, 35, 12, C_SOFT);
        bt_rune(c, 122, 62, 20, 3, C_ACC);
        int x = 4 + text(c, 4, 62, s->free, 1, 1, C_WHITE) + 4;
        text(c, x, 62, "free", 1, 1, C_SOFT);
        return;
    }
    phone_s(c, 108, 7, 9, 14, s->app ? C_WHITE : C_GREY);
    if (s->app) check(c, 136, 14, 12, 3, C_GREEN); else rect(c, 128, 13, 14, 2, C_GREY);
    if (s->wifi) { wifi_s(c, 112, 46, C_WHITE); bars(c, 128, 46, s->bars, C_WHITE); }
    else { wifi_s(c, 112, 46, C_GREY); rect(c, 128, 40, 14, 2, C_GREY); }
    doc_s(c, 108, 56, 9, 12, C_WHITE);
    text(c, 124, 57, s->files, 1, 1, C_WHITE);
    int x = 4 + text(c, 4, 62, s->free, 1, 1, C_WHITE) + 4;
    text(c, x, 62, "free", 1, 1, C_SOFT);
}

/* C: the card first: the ID and icons on the top line, the file count the hero with the free space beside it, the
 * name on the bottom line.  Without a bond the hint takes the hero's place. */
static void idle_c(const cv_t *c, const st_t *s) {
    text(c, 4, 2, ID, 2, 2, ID_COL);
    icons(c, 157, 3, s);
    if (!s->bond) {
        hold_glyph(c, 30, 42, 11, C_WHITE);
        text(c, 46, 37, "2s", 1, 1, C_WHITE);
        arrow_right(c, 64, 42, 14, C_SOFT);
        bt_rune(c, 92, 42, 22, 3, C_ACC);
    } else {
        doc_s(c, 6, 28, 16, 22, C_WHITE);
        text(c, 28, 26, s->files, 3, 3, C_WHITE);
    }
    text(c, 112, 30, s->free, 1, 1, C_WHITE);
    text(c, 112, 44, "free", 1, 1, C_SOFT);
    text(c, 4, 64, "HoopLoop Stick", 1, 1, C_SOFT);
}

/* ---- portrait idle A (80 x 160) ---- */
static void idle_a_portrait(const cv_t *c, const st_t *s) {
    text_c(c, 40, 4, "HoopLoop", 1, 1, C_SOFT);
    text_c(c, 40, 17, "Stick", 1, 1, C_SOFT);
    int w = 9 + (s->wifi ? 15 : 0) + (s->bond ? 14 : 0);
    icons(c, 40 + w / 2, 34, s);
    text_c(c, 40, 56, "WW", 3, 3, ID_COL);
    text_c(c, 40, 92, "8M", 3, 3, ID_COL);
    if (!s->bond) {
        hold_glyph(c, 24, 136, 9, C_WHITE);
        text(c, 38, 131, "2s", 1, 1, C_WHITE);
        bt_rune(c, 40, 152, 12, 2, C_ACC);
        return;
    }
    int w1 = 9 + 3 + text_w(s->files, 1), x = 40 - w1 / 2;
    doc_s(c, x, 129, 9, 12, C_WHITE);
    text(c, x + 12, 130, s->files, 1, 1, C_WHITE);
    int w2 = text_w(s->free, 1) + 4 + text_w("free", 1);
    x = 40 - w2 / 2;
    x += text(c, x, 146, s->free, 1, 1, C_WHITE) + 4;
    text(c, x, 146, "free", 1, 1, C_SOFT);
}

/* ---- pairing ---- */

/* B (decided): the Bluetooth rune + "HoopLoop Stick" (the chooser's words), the ID the hero, time = bottom line. */
static void pair_b(const cv_t *c, const lcd_scene_t *s) {
    const char *nm = "HoopLoop Stick";
    int tw = text_w(nm, 1), w = 9 + 5 + tw, x0 = 80 - w / 2;
    bt_rune(c, x0 + 4, 8, 12, 2, C_ACC);
    text(c, x0 + 14, 3, nm, 1, 1, C_WHITE);
    text_c(c, 80, 22, ID, 4, 4, ID_COL);
    line_bottom(c, s->ring, C_ACC);
}

/* B2: B plus where to look: a phone, with blue dots walking to it; the ID one size smaller to make room. */
static void pair_b2(const cv_t *c, const lcd_scene_t *s) {
    const char *nm = "HoopLoop Stick";
    int tw = text_w(nm, 1), w = 9 + 5 + tw, x0 = 80 - w / 2;
    bt_rune(c, x0 + 4, 8, 12, 2, C_ACC);
    text(c, x0 + 14, 3, nm, 1, 1, C_WHITE);
    text(c, 8, 26, ID, 3, 3, ID_COL);
    dots(c, 102, 41, 9, 2, s->anim, C_ACC);
    phone(c, 140, 41, 18, 32, C_WHITE);
    line_bottom(c, s->ring, C_ACC);
}

static void pair_b_portrait(const cv_t *c, const lcd_scene_t *s) {
    bt_rune(c, 40, 11, 14, 2, C_ACC);
    text_c(c, 40, 24, "HoopLoop", 1, 1, C_WHITE);
    text_c(c, 40, 37, "Stick", 1, 1, C_WHITE);
    text_c(c, 40, 60, "WW", 3, 3, ID_COL);
    text_c(c, 40, 98, "8M", 3, 3, ID_COL);
    line_at(c, 8, 148, 64, s->ring, C_ACC);
}

/* ---- the other proposed screens ---- */

static void p_code(const cv_t *c, const lcd_scene_t *s) {
    lcd_code_layout_t cl;
    char g1[4], g2[4], nm[24];
    lcd_code_layout(s, &cl);
    code_groups(s, g1, g2);
    snprintf(nm, sizeof nm, "HoopLoop Stick %s", ID);
    int tw = text_w(nm, 1), w = 10 + 5 + tw, x0 = 80 - w / 2;
    lock(c, x0 + 5, 1, 10, C_WHITE);
    text(c, x0 + 15, 3, nm, 1, 1, C_WHITE);
    text(c, cl.grp[0].x, 22, g1, CODE_SX, CODE_SY, C_WHITE);
    text(c, cl.grp[1].x, 22, g2, CODE_SX, CODE_SY, C_WHITE);
    line_bottom(c, s->ring, C_ACC);
}

static void p_hold_pair(const cv_t *c, const lcd_scene_t *s) {
    ring(c, 80, 40, 36, 5, s->ring, C_ACC);
    bt_rune(c, 80, 40, 36, 4, C_WHITE);
}

/* Receiving: the file on the top line (its name when every byte is printable ASCII, else a file icon + its extension),
 * the percent the hero, bytes so far / size on the second line, the bottom line the progress. */
static void receiving(const cv_t *c, const lcd_scene_t *s, const char *top, int icon) {
    char b[24];
    arrow_down(c, 9, 2, 12, C_ACC);
    int x = 20;
    if (icon) { doc_s(c, x, 2, 9, 12, C_WHITE); x += 13; }
    text(c, x, 3, top, 1, 1, C_WHITE);
    snprintf(b, sizeof b, "%u%%", (unsigned)s->value);
    text_c(c, 80, 20, b, 3, 3, C_WHITE);
    text_c(c, 80, 58, "640 / 1000 KB", 1, 1, C_SOFT);
    line_bottom(c, s->ring, C_ACC);
}
static void p_receiving(const cv_t *c, const lcd_scene_t *s) { receiving(c, s, "rose.pes", 0); }
static void p_receiving_k(const cv_t *c, const lcd_scene_t *s) { receiving(c, s, ".pes", 1); }

/* Wi-Fi: the network's name on the top line when it is printable ASCII (else the line stays empty), the waves the
 * hero; joined adds the check and the signal bars beside the name. */
static void p_wifi_connecting(const cv_t *c, const lcd_scene_t *s) {
    text_c(c, 80, 3, "HomeNet", 1, 1, C_WHITE);
    waves(c, 80, 70, 0, 5, s->anim + 1, C_ACC, C_GREY);
}

static void p_wifi_ok(const cv_t *c, const lcd_scene_t *s) {
    (void)s;
    int w = text_w("HomeNet", 1) + 6 + 11, x = 80 - w / 2;
    x += text(c, x, 3, "HomeNet", 1, 1, C_WHITE) + 6;
    bars(c, x, 14, 3, C_WHITE);
    waves(c, 56, 70, 0, 4, 3, C_WHITE, C_WHITE);
    disc(c, 112, 44, 18, C_GREEN);
    check(c, 112, 44, 18, 4, C_WHITE);
}

static void p_card_unreadable(const cv_t *c, const lcd_scene_t *s) {
    (void)s;
    card(c, 36, 40, 40, 52, C_WHITE);
    text_c(c, 36, 30, "?", 3, 3, C_AMBER);
    text(c, 74, 18, "exFAT", 2, 2, C_WHITE);
    text(c, 74, 48, "256 GB", 1, 1, C_SOFT);
}

static void p_preparing(const cv_t *c, const lcd_scene_t *s) {
    card(c, 36, 40, 40, 52, C_WHITE);
    text(c, 74, 18, "FAT32", 2, 2, C_WHITE);
    dots(c, 82, 54, 12, 3, s->anim, C_ACC);
}

static void p_idle_away(const cv_t *c, const lcd_scene_t *s) { (void)s; idle_a(c, &STATES[1]); }
static void p_idle_app(const cv_t *c, const lcd_scene_t *s) { (void)s; idle_a(c, &STATES[2]); }
static void p_idle_wifi(const cv_t *c, const lcd_scene_t *s) { (void)s; idle_a(c, &STATES[3]); }
static void p_nobond(const cv_t *c, const lcd_scene_t *s) { (void)s; idle_a(c, &STATES[0]); }

typedef void (*pfn)(const cv_t *, const lcd_scene_t *);
typedef struct {
    const char *name;
    uint8_t now_id;   /* today's scene, SC_COUNT = none */
    pfn fn;           /* NULL = the firmware's picture is kept */
    uint32_t value;
    uint16_t ring;
    uint8_t anim, badge;
} screen_t;

static const screen_t SCREENS[] = {
    { "boot", SC_BOOT, NULL, 0, 0, 1, 0 },
    { "pair", SC_PAIR_OPEN, pair_b, 292, 973, 1, 0 },
    { "pair-b2", SC_COUNT, pair_b2, 292, 973, 1, 0 },
    { "pair-late", SC_PAIR_OPEN, pair_b, 38, 127, 2, 0 },
    { "code", SC_CODE, p_code, 482913, 700, 0, 0 },
    { "wrong-code", SC_WRONG_CODE, NULL, 0, 0, 0, 0 },
    { "connected", SC_CONNECTED, NULL, 0, 0, 0, 0 },
    { "nobond", SC_IDLE, p_nobond, 0, 0, 0, 0 },
    { "idle", SC_IDLE, p_idle_away, 0, 0, 0, 0 },
    { "idle-app", SC_IDLE_APP, p_idle_app, 0, 0, 0, 1 },
    { "idle-wifi", SC_IDLE_APP, p_idle_wifi, 0, 0, 0, 1 },
    { "hold-pair", SC_HOLD_PAIR, p_hold_pair, 0, 600, 0, 0 },
    { "receiving", SC_RECEIVING, p_receiving, 64, 640, 0, 0 },
    { "receiving-k", SC_RECEIVING, p_receiving_k, 64, 640, 0, 0 },
    { "done", SC_DONE, NULL, 0, 0, 0, 0 },
    { "failed", SC_FAILED, NULL, 0, 0, 0, 0 },
    { "busy-disk", SC_BUSY_DISK, NULL, 0, 0, 1, 0 },
    { "no-card", SC_NO_CARD, NULL, 0, 0, 0, 0 },
    { "card-unreadable", SC_CARD_UNREADABLE, p_card_unreadable, 0, 0, 0, 0 },
    { "card-readonly", SC_CARD_READONLY, NULL, 0, 0, 0, 0 },
    { "preparing", SC_PREPARING, p_preparing, 0, 0, 1, 0 },
    { "wifi-connecting", SC_WIFI_CONNECTING, p_wifi_connecting, 0, 0, 1, 0 },
    { "wifi-ok", SC_COUNT, p_wifi_ok, 0, 0, 0, 0 },
    { "wifi-failed", SC_WIFI_FAILED, NULL, 0, 0, 0, 0 },
    { "hold-reset", SC_HOLD_RESET, NULL, 4, 430, 0, 0 },
    { "error", SC_ERROR, NULL, 1, 0, 0, 0 },
};

static uint16_t PX[LCD_PANEL_W * LCD_PANEL_W];   /* 160 x 160: room for portrait, stride LCD_PANEL_W */

static void write_ppm(const char *dir, const char *name, int w, int h) {
    char path[512];
    snprintf(path, sizeof path, "%s/%s.ppm", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); exit(1); }
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            unsigned v = PX[y * LCD_PANEL_W + x];
            unsigned r = (v >> 11) & 31, g = (v >> 5) & 63, b = v & 31;
            fputc((int)((r << 3) | (r >> 2)), f); fputc((int)((g << 2) | (g >> 4)), f); fputc((int)((b << 3) | (b >> 2)), f);
        }
    fclose(f);
}

static cv_t canvas(int w, int h) {
    for (unsigned i = 0; i < sizeof PX / sizeof PX[0]; i++) PX[i] = C_BLACK;
    cv_t c = { PX, 0, h, 0, w, h };
    return c;
}

static lcd_scene_t scene(const screen_t *m) {
    lcd_scene_t s;
    memset(&s, 0, sizeof s);
    strcpy(s.stick, ID);
    s.stick_rgb = 0x00ACC1;   /* today's pictures keep today's per-stick colour */
    s.value = m->value; s.ring = m->ring; s.anim = m->anim; s.app_badge = m->badge;
    return s;
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: lcd_screens_r2 <outdir>\n"); return 2; }
    const char *dir = argv[1];
    char nm[96];
    int n = 0;
    for (unsigned i = 0; i < sizeof SCREENS / sizeof SCREENS[0]; i++) {
        const screen_t *m = &SCREENS[i];
        lcd_scene_t s = scene(m);
        if (m->now_id != SC_COUNT) {
            canvas(160, 80);
            s.id = m->now_id;
            lcd_render_band(&s, 0, PX, 0, LCD_PANEL_H);
            snprintf(nm, sizeof nm, "c-%s-r2", m->name);
            write_ppm(dir, nm, 160, 80); n++;
        }
        cv_t c = canvas(160, 80);
        if (m->fn) m->fn(&c, &s);
        else { s.id = m->now_id; s.stick_rgb = 0xFFFFFF; lcd_render_band(&s, 0, PX, 0, LCD_PANEL_H); }
        snprintf(nm, sizeof nm, "p-%s-r2", m->name);
        write_ppm(dir, nm, 160, 80); n++;
    }
    void (*layouts[3])(const cv_t *, const st_t *) = { idle_a, idle_b, idle_c };
    for (int l = 0; l < 3; l++)
        for (int k = 0; k < 4; k++) {
            cv_t c = canvas(160, 80);
            layouts[l](&c, &STATES[k]);
            snprintf(nm, sizeof nm, "idle-%c-%s-r2", 'a' + l, STATE_TAG[k]);
            write_ppm(dir, nm, 160, 80); n++;
        }
    for (int k = 0; k < 4; k++) {
        cv_t c = canvas(80, 160);
        idle_a_portrait(&c, &STATES[k]);
        snprintf(nm, sizeof nm, "portrait-idle-%s-r2", STATE_TAG[k]);
        write_ppm(dir, nm, 80, 160); n++;
    }
    lcd_scene_t s = scene(&SCREENS[1]);
    cv_t c = canvas(80, 160);
    pair_b_portrait(&c, &s);
    write_ppm(dir, "portrait-pair-r2", 80, 160); n++;
    printf("%d pictures; HoopLoop Stick = %d px at scale 1; HoopLoop Stick WW8M = %d\n", n, text_w("HoopLoop Stick", 1),
           text_w("HoopLoop Stick WW8M", 1));
    return 0;
}
