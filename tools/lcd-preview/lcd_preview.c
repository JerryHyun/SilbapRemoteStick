/* lcd-preview: renders every LCD scene, in all four orientations, with the SAME drawing code the firmware uses
 * (main/lcd_render.c, driven by main/lcd_scene.c), and writes binary PPM files.  tools/lcd-preview/to_png.py turns
 * them into scaled PNGs, greyscale versions and contact sheets.
 *
 *   lcd_preview <outdir>        writes <outdir>/NN_<name>_r<rot>.ppm (rot 0..3) for every scene
 *   lcd_preview --final <outdir> writes the approved round-2 set (<name>-final.ppm, portrait-<name>-final.ppm) with
 *                               the values of the r2 sheets; screens_final.sh turns them into the final sheets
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

static void write_ppm_wh(const char *path, const uint16_t *px, int w, int h) {
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); exit(1); }
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int i = 0; i < w * h; i++) {
        unsigned v = px[i];
        unsigned r = (v >> 11) & 31, g = (v >> 5) & 63, b = v & 31;
        fputc((int)((r << 3) | (r >> 2)), f); fputc((int)((g << 2) | (g >> 4)), f); fputc((int)((b << 3) | (b >> 2)), f);
    }
    fclose(f);
}

static void write_ppm(const char *path, const uint16_t *px) { write_ppm_wh(path, px, LCD_PANEL_W, LCD_PANEL_H); }

/* Portrait (rot 1) as the person sees it: 80 x 160, logical (x, y) = panel (159 - y, x). */
static void write_ppm_portrait(const char *path, const uint16_t *px) {
    static uint16_t lg[LCD_PANEL_W * LCD_PANEL_H];
    for (int y = 0; y < LCD_PANEL_W; y++)
        for (int x = 0; x < LCD_PANEL_H; x++) lg[y * LCD_PANEL_H + x] = px[x * LCD_PANEL_W + (LCD_PANEL_W - 1 - y)];
    write_ppm_wh(path, lg, LCD_PANEL_H, LCD_PANEL_W);
}


/* ---- --final: the approved round-2 set, with the values of the r2 sheets, through ls_select + lcd_render ---- */

static void base(lcd_in_t *in) {           /* a stick in use: one paired app, a counted card */
    strcpy(in->id, "WW8M");
    in->bonds = 1;
    in->files_known = true; in->files = 38;
    in->free_known = true; in->free_bytes = 12400000000ull;
    in->prep_profile = -1;
}
static void f_nobond(lcd_in_t *in)   { in->bonds = 0; }
static void f_away(lcd_in_t *in)     { (void)in; }
static void f_app(lcd_in_t *in)      { in->apps = 1; }
static void f_wifi(lcd_in_t *in)     { in->apps = 1; in->wifi = LS_WIFI_ONLINE; in->rssi = -60; strcpy(in->ssid, "HomeNet"); }
static void f_pair(lcd_in_t *in)     { in->bonds = 0; in->pair = LS_PAIR_OPEN; in->pair_secs = 240; }
static void f_pair_late(lcd_in_t *in){ in->bonds = 0; in->pair = LS_PAIR_OPEN; in->pair_secs = 25; }
static void f_code(lcd_in_t *in)     { in->bonds = 0; in->pair = LS_PAIR_CODE; in->passkey = 482913; in->code_secs = 42; }
static void f_recv(lcd_in_t *in)     { in->apps = 1; in->receiving = true; in->percent = 64; strcpy(in->rx_name, "rose.pes");
                                       in->rx_have = 640000; in->rx_size = 1000000; }
static void f_recv_k(lcd_in_t *in)   { f_recv(in); strcpy(in->rx_name, "\xEC\x9E\xA5\xEB\xAF\xB8.pes"); }
static void f_wifi_conn(lcd_in_t *in){ in->apps = 1; in->wifi = LS_WIFI_CONNECTING; strcpy(in->ssid, "HomeNet"); }
static void f_unread(lcd_in_t *in)   { in->card = LS_CARD_UNREADABLE; in->card_kind = 3 /* CARD_EXFAT_OR_NTFS */;
                                       in->card_bytes = 255869321216ull; }
static void f_prep(lcd_in_t *in)     { in->busy = LS_BUSY_PREP; in->prep_profile = 0; }
static void f_nocard(lcd_in_t *in)   { in->card = LS_CARD_NONE; }
static void f_ro(lcd_in_t *in)       { in->card = LS_CARD_READONLY; }
static void f_busy(lcd_in_t *in)     { in->busy = LS_BUSY_DISK; }
static void f_holdpair(lcd_in_t *in) { in->btn_down = true; in->btn_ms = 1500; }
static void f_holdreset(lcd_in_t *in){ in->btn_down = true; in->btn_ms = 11000; }
static void f_error(lcd_in_t *in)    { in->fw_error = LS_ERR_USB; }
static void f_boot(lcd_in_t *in)     { in->booting = true; }

/* ev: a notice raised just before (LE_NONE = none); joined: Wi-Fi was connecting on the pass before */
#define LE_NONE ((lcd_event_t)0)
typedef struct { const char *name; void (*setup)(lcd_in_t *); lcd_event_t ev; int joined; } fspec_t;
static const fspec_t FINAL[] = {
    { "idle-nobond", f_nobond, LE_NONE, 0 }, { "idle-away", f_away, LE_NONE, 0 }, { "idle-app", f_app, LE_NONE, 0 },
    { "idle-wifi", f_wifi, LE_NONE, 0 }, { "boot", f_boot, LE_NONE, 0 }, { "pair", f_pair, LE_NONE, 0 },
    { "pair-late", f_pair_late, LE_NONE, 0 }, { "code", f_code, LE_NONE, 0 }, { "wrong-code", f_nobond, LE_WRONG_CODE, 0 },
    { "connected", f_app, LE_CONNECTED, 0 }, { "hold-pair", f_holdpair, LE_NONE, 0 }, { "receiving", f_recv, LE_NONE, 0 },
    { "receiving-k", f_recv_k, LE_NONE, 0 }, { "done", f_app, LE_DONE, 0 }, { "wifi-connecting", f_wifi_conn, LE_NONE, 0 },
    { "wifi-ok", f_wifi, LE_NONE, 1 }, { "wifi-failed", f_app, LE_WIFI_FAILED, 0 }, { "no-card", f_nocard, LE_NONE, 0 },
    { "card-unreadable", f_unread, LE_NONE, 0 }, { "card-readonly", f_ro, LE_NONE, 0 }, { "preparing", f_prep, LE_NONE, 0 },
    { "busy-disk", f_busy, LE_NONE, 0 }, { "failed", f_app, LE_FAILED, 0 }, { "error", f_error, LE_NONE, 0 },
    { "hold-reset", f_holdreset, LE_NONE, 0 },
};

static int final_set(const char *dir) {
    static uint16_t px[LCD_PANEL_W * LCD_PANEL_H];
    for (unsigned i = 0; i < sizeof FINAL / sizeof FINAL[0]; i++)
        for (int rot = 0; rot < 2; rot++) {
            lcd_state_t st; ls_init(&st, (uint8_t)rot);
            lcd_in_t in; memset(&in, 0, sizeof in);
            base(&in);
            FINAL[i].setup(&in);
            if (FINAL[i].joined) {
                lcd_in_t was = in; was.wifi = LS_WIFI_CONNECTING;
                (void)ls_select(&st, &was, T0 - 100);
            }
            if (FINAL[i].ev != LE_NONE) ls_event(&st, FINAL[i].ev, T0 - 100);
            lcd_scene_t s = ls_select(&st, &in, T0);
            lcd_render_band(&s, T0, px, 0, LCD_PANEL_H);
            char path[512];
            snprintf(path, sizeof path, "%s/%s%s-final.ppm", dir, rot ? "portrait-" : "", FINAL[i].name);
            if (rot) write_ppm_portrait(path, px); else write_ppm(path, px);
        }
    printf("%u final pictures x 2 orientations\n", (unsigned)(sizeof FINAL / sizeof FINAL[0]));
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 3 && strcmp(argv[1], "--final") == 0) return final_set(argv[2]);
    if (argc < 2) { fprintf(stderr, "usage: lcd_preview [--final] <outdir>\n"); return 2; }
    static uint16_t px[LCD_PANEL_W * LCD_PANEL_H];
    for (unsigned i = 0; i < sizeof SPECS / sizeof SPECS[0]; i++) {
        for (int rot = 0; rot < 4; rot++) {
            lcd_state_t st; ls_init(&st, (uint8_t)rot);
            lcd_in_t in; memset(&in, 0, sizeof in);
            strcpy(in.id, "R2W9");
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
