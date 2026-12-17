/* lcd-preview: renders every LCD scene, in all four orientations, with the SAME drawing code the firmware uses
 * (main/lcd_render.c, driven by main/lcd_scene.c), and writes binary PPM files.  tools/lcd-preview/to_png.py turns
 * them into scaled PNGs, greyscale versions and contact sheets.
 *
 *   lcd_preview <outdir>        writes <outdir>/NN_<name>_r<rot>.ppm (rot 0..3) for every scene
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lcd_render.h"
#include "lcd_scene.h"

typedef struct { const char *name; void (*setup)(lcd_state_t *, lcd_in_t *, uint32_t); uint32_t now; } spec_t;

#define T0 100000u
static void s_boot(lcd_state_t *st, lcd_in_t *in, uint32_t now) { (void)st; (void)now; in->booting = true; }
static void s_idle(lcd_state_t *st, lcd_in_t *in, uint32_t now) { (void)st; (void)in; (void)now; }
static void s_idle_app(lcd_state_t *st, lcd_in_t *in, uint32_t now) { (void)st; (void)now; in->apps = 1; }
static void s_pair(lcd_state_t *st, lcd_in_t *in, uint32_t now) { (void)st; (void)now; in->pair = LS_PAIR_OPEN; in->pair_secs = 299; }
static void s_code(lcd_state_t *st, lcd_in_t *in, uint32_t now) { (void)st; (void)now; in->pair = LS_PAIR_CODE; in->passkey = 482913; in->code_secs = 42; }
static void s_wrong(lcd_state_t *st, lcd_in_t *in, uint32_t now) { (void)in; ls_event(st, LE_WRONG_CODE, now); }
static void s_conn(lcd_state_t *st, lcd_in_t *in, uint32_t now) { (void)in; ls_event(st, LE_CONNECTED, now); }
static void s_recv(lcd_state_t *st, lcd_in_t *in, uint32_t now) { (void)st; (void)now; in->receiving = true; in->percent = 37; }
static void s_recv100(lcd_state_t *st, lcd_in_t *in, uint32_t now) { (void)st; (void)now; in->receiving = true; in->percent = 100; }
static void s_busy(lcd_state_t *st, lcd_in_t *in, uint32_t now) { (void)st; (void)now; in->busy = LS_BUSY_DISK; }
static void s_prep(lcd_state_t *st, lcd_in_t *in, uint32_t now) { (void)st; (void)now; in->busy = LS_BUSY_PREP; }
static void s_done(lcd_state_t *st, lcd_in_t *in, uint32_t now) { (void)in; ls_event(st, LE_DONE, now); }
static void s_failed(lcd_state_t *st, lcd_in_t *in, uint32_t now) { (void)in; ls_event(st, LE_FAILED, now); }
static void s_nocard(lcd_state_t *st, lcd_in_t *in, uint32_t now) { (void)st; (void)now; in->card = LS_CARD_NONE; }
static void s_unread(lcd_state_t *st, lcd_in_t *in, uint32_t now) { (void)st; (void)now; in->card = LS_CARD_UNREADABLE; }
static void s_ro(lcd_state_t *st, lcd_in_t *in, uint32_t now) { (void)st; (void)now; in->card = LS_CARD_READONLY; }
static void s_wifi(lcd_state_t *st, lcd_in_t *in, uint32_t now) { (void)st; (void)now; in->wifi = LS_WIFI_CONNECTING; }
static void s_wififail(lcd_state_t *st, lcd_in_t *in, uint32_t now) { (void)in; ls_event(st, LE_WIFI_FAILED, now); }
static void s_ident(lcd_state_t *st, lcd_in_t *in, uint32_t now) { (void)st; (void)now; in->identify = true; }
static void s_refresh(lcd_state_t *st, lcd_in_t *in, uint32_t now) { (void)in; ls_event(st, LE_REFRESH, now); }
static void s_holdpair(lcd_state_t *st, lcd_in_t *in, uint32_t now) { (void)st; (void)now; in->btn_down = true; in->btn_ms = 1500; }
static void s_holdreset(lcd_state_t *st, lcd_in_t *in, uint32_t now) { (void)st; (void)now; in->btn_down = true; in->btn_ms = 11000; }
static void s_release(lcd_state_t *st, lcd_in_t *in, uint32_t now) { (void)st; (void)now; in->btn_down = true; in->btn_ms = 16500; }
static void s_error(lcd_state_t *st, lcd_in_t *in, uint32_t now) { (void)st; (void)now; in->fw_error = LS_ERR_USB; }

static const spec_t SPECS[] = {
    { "boot", s_boot, T0 }, { "idle", s_idle, T0 }, { "idle_app", s_idle_app, T0 }, { "pair_open", s_pair, T0 },
    { "code", s_code, T0 }, { "wrong_code", s_wrong, T0 }, { "connected", s_conn, T0 }, { "receiving", s_recv, T0 },
    { "receiving100", s_recv100, T0 }, { "busy_disk", s_busy, T0 }, { "preparing", s_prep, T0 }, { "done", s_done, T0 },
    { "failed", s_failed, T0 }, { "no_card", s_nocard, T0 }, { "card_unreadable", s_unread, T0 },
    { "card_readonly", s_ro, T0 }, { "wifi_connecting", s_wifi, T0 }, { "wifi_failed", s_wififail, T0 },
    { "identify_a", s_ident, 500u * 2 }, { "identify_b", s_ident, 500u * 3 }, { "refresh", s_refresh, T0 },
    { "hold_pair", s_holdpair, T0 }, { "hold_reset", s_holdreset, T0 }, { "release_reset", s_release, T0 },
    { "error", s_error, T0 },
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
    if (argc < 2) { fprintf(stderr, "usage: lcd_preview <outdir>\n"); return 2; }
    static uint16_t px[LCD_PANEL_W * LCD_PANEL_H];
    for (unsigned i = 0; i < sizeof SPECS / sizeof SPECS[0]; i++) {
        for (int rot = 0; rot < 4; rot++) {
            lcd_state_t st; ls_init(&st, (uint8_t)rot);
            lcd_in_t in; memset(&in, 0, sizeof in);
            strcpy(in.id, "R2W9"); in.stick_rgb = 0x00B0C8;
            SPECS[i].setup(&st, &in, SPECS[i].now);
            lcd_scene_t s = ls_select(&st, &in, SPECS[i].now);
            lcd_render_band(&s, SPECS[i].now, px, 0, LCD_PANEL_H);
            char path[512];
            snprintf(path, sizeof path, "%s/%02u_%s_r%d.ppm", argv[1], i, SPECS[i].name, rot);
            write_ppm(path, px);
        }
    }
    printf("%u scenes x 4 orientations\n", (unsigned)(sizeof SPECS / sizeof SPECS[0]));
    return 0;
}
