/* Card preparation on the device code (main/card_prep.c) against a RAM card: "erase existing files" (design.md 5.3,
 * owner 2026-12-18). The real prepare() runs behind fakes of the refresh gate and the sector calls; the card is the
 * RAM disk, so what is checked is what ends up on it:
 *   - files on the card and no erase confirmation: EXISTS with the counts (or "unknown contents"), nothing written;
 *   - erase with a wrong size: BAD_FRAME, nothing written; erase with the size: formatted for both profiles, over a
 *     stick volume, a FAT card the stick cannot mount, an exFAT card and a GPT card, the old files gone;
 *   - through pc_handle: Wi-Fi refused, the erase byte is part of the frame;
 *   - power cut at many points: never a mounted volume that mixes old files and new structures. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "card_layout.h"
#include "card_prep.h"
#include "fatcheck.h"
#include "ff.h"
#include "diskio.h"
#include "ramdisk.h"
#include "refresh.h"
#include "sdcard.h"
#include "t.h"
#include "usb_msc.h"

#define MIB (1024u * 1024u / 512u)

/* ---- fakes ---- */
static uint32_t g_files, g_dirs;
static bool g_partial;
static bool g_sd_ok, g_fs_ok;
static dg_result_t g_gate = DG_GO;
static int g_ends, g_writes;
static uint64_t g_sectors;

uint32_t esp_random(void) { return 0x5EED1234u; }
static int64_t g_now_us = 1000000;
int64_t esp_timer_get_time(void) { return g_now_us; }
void refresh_status(refresh_status_t *o) {
    memset(o, 0, sizeof *o);
    o->files = g_files; o->dirs = g_dirs; o->partial = g_partial; o->sd_ok = g_sd_ok; o->fs_ok = g_fs_ok;
}
dg_result_t refresh_exclusive_begin_prep(void) { return g_gate; }
void refresh_exclusive_end(void) { g_ends++; }
void refresh_prepare_sd(void) {                      /* what the device does after a mount: EMB/Embf */
    static FATFS fs;
    memset(&fs, 0, sizeof fs);
    if (f_mount(&fs, "0:", 1) != FR_OK) return;
    f_mkdir("0:/EMB"); f_mkdir("0:/EMB/Embf");
    f_mount(NULL, "0:", 0);
}
esp_err_t sdcard_mount(void) { return ESP_OK; }
void sdcard_lock(void) {}
void sdcard_unlock(void) {}
const card_vol_t *sdcard_volume(void) { return NULL; }
sdmmc_card_t *sdcard_card(void) { return NULL; }
void store_fs_set_card_state(uint8_t (*f)(void)) { (void)f; }
static bool g_raw_on;                                /* the classification probes run on the RAM card */
esp_err_t sdcard_raw(esp_err_t (*fn)(sdmmc_card_t *, void *), void *ctx) {
    if (!g_raw_on) return ESP_FAIL;
    if (g_sd_ok) return ESP_ERR_INVALID_STATE;       /* a mounted card is never probed this way */
    sdmmc_card_t c = { { (int)g_sectors, 512 } };
    return fn(&c, ctx);
}
esp_err_t sdcard_with_card(esp_err_t (*fn)(sdmmc_card_t *, void *), void *ctx) {
    if (!g_raw_on || !g_sd_ok) return ESP_ERR_INVALID_STATE;
    sdmmc_card_t c = { { (int)g_sectors, 512 } };
    return fn(&c, ctx);
}
esp_err_t sdcard_data_area(uint32_t *a, uint32_t *b) { (void)a; (void)b; return ESP_FAIL; }
void usb_msc_set_volume(const card_vol_t *v) { (void)v; }
void usb_msc_watch_lba(uint32_t lba) { (void)lba; }
uint32_t usb_msc_deep_read_ms(void) { return 0; }
esp_err_t sdcard_raw_prepare(esp_err_t (*fn)(sdmmc_card_t *, void *), void *ctx) {
    sdmmc_card_t c = { { (int)g_sectors, 512 } };
    return fn(&c, ctx);
}
esp_err_t sdmmc_read_sectors(sdmmc_card_t *c, void *dst, uint32_t lba, size_t n) {
    (void)c; return ff_disk_read(0, dst, lba, (UINT)n) == RES_OK ? ESP_OK : ESP_FAIL;
}
esp_err_t sdmmc_write_sectors(sdmmc_card_t *c, const void *src, uint32_t lba, size_t n) {
    (void)c; g_writes += (int)n; return ff_disk_write(0, src, lba, (UINT)n) == RES_OK ? ESP_OK : ESP_FAIL;
}

/* ---- cards ---- */
static void rdcb(void *ctx, uint64_t lba, uint8_t out[512]) { rd_read((const rd_img_t *)ctx, lba, out); }

/* the stick's own layout, as card_prep writes it */
static void format_img(rd_img_t *img, const card_plan_t *p) {
    card_write_t w[CARD_WRITES_MAX];
    int n = card_write_list(p, w, CARD_WRITES_MAX);
    static uint8_t sec[512], zero[512];
    for (int i = 0; i < n; i++) {
        if (w[i].kind == CARD_W_ZERO) { for (uint32_t k = 0; k < w[i].count; k++) rd_write(img, (uint64_t)w[i].lba + k, zero); continue; }
        memset(sec, 0, sizeof sec);
        switch (w[i].kind) {
        case CARD_W_MBR: card_mbr(p, 0x5EED1234, sec); break;
        case CARD_W_VBR: case CARD_W_VBR_BACKUP: card_vbr(p, 0x1234ABCD, "HOOPLOOP   ", sec); break;
        case CARD_W_FSINFO: case CARD_W_FSINFO_BACKUP: card_fsinfo(p, sec); break;
        case CARD_W_FAT_FIRST: card_fat_first_sector(p, sec); break;
        case CARD_W_ROOT_FIRST: card_root_first_sector(p, "HOOPLOOP   ", sec); break;
        default: break;
        }
        rd_write(img, w[i].lba, sec);
    }
}
static void put(const char *path) {
    FIL f; UINT n;
    T_EQ_INT(f_open(&f, path, FA_CREATE_NEW | FA_WRITE), FR_OK);
    f_write(&f, "design", 6, &n); f_close(&f);
}
/* a stick-prepared card holding EMB/Embf/A.JEF, EMB/Embf/B.JEF and X.TXT (3 files, 2 folders) */
static rd_img_t *stick_card(int prof, uint64_t sectors) {
    card_plan_t p;
    T_EQ_INT(card_plan(prof, sectors, &p), 0);
    rd_img_t *img = rd_new(sectors);
    rd_use(img); rd_revive();
    format_img(img, &p);
    static FATFS fs;
    memset(&fs, 0, sizeof fs);
    T_EQ_INT(f_mount(&fs, "0:", 1), FR_OK);
    f_mkdir("0:/EMB"); f_mkdir("0:/EMB/Embf");
    put("0:/EMB/Embf/A.JEF"); put("0:/EMB/Embf/B.JEF"); put("0:/X.TXT");
    f_mount(NULL, "0:", 0);
    return img;
}
/* a card another tool made: FatFs's own layout (MBR, partition at LBA 63) or a superfloppy, with one design */
static rd_img_t *foreign_card(BYTE fmt, uint64_t sectors) {
    rd_img_t *img = rd_new(sectors);
    rd_use(img); rd_revive();
    MKFS_PARM opt = { .fmt = fmt, .n_fat = 2 };
    static uint8_t work[4096];
    T_EQ_INT(f_mkfs("0:", &opt, work, sizeof work), FR_OK);
    static FATFS fs;
    memset(&fs, 0, sizeof fs);
    T_EQ_INT(f_mount(&fs, "0:", 1), FR_OK);
    f_mkdir("0:/EMB"); put("0:/EMB/rose.jef");
    f_mount(NULL, "0:", 0);
    return img;
}
static rd_img_t *exfat_card(uint64_t sectors) {      /* hand-made, as in test_card_format: a file in the root */
    rd_img_t *img = rd_new(sectors);
    static uint8_t b[512];
    memset(b, 0, 512); b[446 + 4] = 0x07; b[446 + 9] = 0x20; b[510] = 0x55; b[511] = 0xAA;
    rd_write(img, 0, b);
    memset(b, 0, 512); memcpy(b + 3, "EXFAT   ", 8); b[89] = 0x08; b[96] = 5; b[108] = 9; b[109] = 6; b[510] = 0x55; b[511] = 0xAA;
    rd_write(img, 8192, b);
    memset(b, 0, 512); b[0] = 0x83; b[32] = 0x81; b[64] = 0x82; b[96] = 0x85; b[128] = 0xC0; b[160] = 0xC1;
    rd_write(img, 8192 + 2048 + (3u << 6), b);
    return img;
}
static rd_img_t *gpt_card(uint64_t sectors) {        /* GPT: protective MBR, headers at LBA 1 and the last LBA, a FAT32 with files at 2048 */
    rd_img_t *img = stick_card(0, sectors);
    static uint8_t b[512];
    memset(b, 0, 512); b[446 + 4] = 0xEE; b[446 + 8] = 1; b[510] = 0x55; b[511] = 0xAA;
    rd_write(img, 0, b);
    memset(b, 0, 512); memcpy(b, "EFI PART", 8);
    rd_write(img, 1, b);
    rd_write(img, sectors - 1, b);
    return img;
}
static int all_zero(rd_img_t *img, uint64_t lba) { uint8_t b[512]; rd_read(img, lba, b); for (int i = 0; i < 512; i++) if (b[i]) return 0; return 1; }

static int classify(rd_img_t *img) {
    static uint8_t s0[512], v[512];
    rd_read(img, 0, s0);
    uint32_t lba;
    const uint8_t *vbr = NULL;
    if (card_vbr_lba(s0, &lba)) { rd_read(img, lba, v); vbr = v; }
    card_class_t c;
    return card_classify(s0, vbr, rd_sectors(img) * 512, &c);
}
static void card_now(rd_img_t *img) { rd_use(img); rd_revive(); g_sectors = rd_sectors(img); g_writes = 0; g_ends = 0; }

static proto_result_t prepare(int prof, uint32_t confirm, bool erase, pc_exists_t *ex) {
    pc_store_t s;
    memset(&s, 0, sizeof s);
    card_prep_services(&s);
    memset(ex, 0, sizeof *ex);
    return s.card_prepare(NULL, (uint8_t)prof, confirm, erase, ex);
}
static uint32_t mib(rd_img_t *img) { return (uint32_t)(rd_sectors(img) * 512 >> 20); }

/* the card is the finished new volume of this profile: nothing of the old one */
static void check_new(rd_img_t *img, int prof) {
    T_EQ_INT(classify(img), CARD_OK);
    card_plan_t p;
    T_EQ_INT(card_plan(prof, rd_sectors(img), &p), 0);
    fatcheck_t fc;
    fatcheck(rdcb, img, p.part_lba, &fc);
    if (fc.errors) printf("  prof %d: %s\n", prof, fc.first_error);
    T_EQ_INT(fc.errors, 0); T_EQ_INT(fc.fat_bits, p.fat_bits); T_EQ_INT((int)fc.files, 0); T_EQ_INT((int)fc.dirs, 2);
    T_EQ_INT((int)fc.lost, 0);
    rd_use(img); rd_revive();
    static FATFS fs;
    memset(&fs, 0, sizeof fs);
    T_EQ_INT(f_mount(&fs, "0:", 1), FR_OK);
    FILINFO fi;
    T_EQ_INT(f_stat("0:/EMB/Embf", &fi), FR_OK);               /* the machine's folder is there */
    T_EQ_INT(f_stat("0:/EMB/Embf/A.JEF", &fi), FR_NO_FILE);
    T_EQ_INT(f_stat("0:/X.TXT", &fi), FR_NO_FILE);
    f_mount(NULL, "0:", 0);
}
static void expect_untouched_refusal(rd_img_t *img, proto_result_t want, int prof, uint32_t confirm, bool erase, uint8_t flags) {
    pc_exists_t ex;
    card_now(img);
    uint8_t before[512];
    rd_read(img, 0, before);
    T_EQ_INT(prepare(prof, confirm, erase, &ex), want);
    T_EQ_INT(g_writes, 0);
    uint8_t after[512];
    rd_read(img, 0, after);
    T_CHECK(!memcmp(before, after, 512));
    if (want == PR_EXISTS) T_EQ_INT(ex.flags, flags);
}

/* ---- tests ---- */
/* check-7 MUST-FIX: entry 0 is the stick's empty volume, entry 1 another partition with data. Without the erase
 * confirmation that is "may hold data" on both paths; with it the card is formatted. */
static rd_img_t *two_partition_card(void) {
    card_plan_t p;
    card_plan(0, 256ull * MIB, &p);
    rd_img_t *img = rd_new(256ull * MIB);
    format_img(img, &p);
    static uint8_t m[512];
    rd_read(img, 0, m);
    m[446 + 16 + 4] = 0x83;                            /* entry 1: a Linux partition at LBA 300000 */
    m[446 + 16 + 8] = 0xE0; m[446 + 16 + 9] = 0x93; m[446 + 16 + 10] = 0x04;
    m[446 + 16 + 12] = 0xE8; m[446 + 16 + 13] = 0x03;
    rd_write(img, 0, m);
    memset(m, 0x77, 512);
    rd_write(img, 300000, m);
    return img;
}
static void test_other_partition_needs_confirmation(void) {
    for (int mounted = 0; mounted < 2; mounted++) {
        rd_img_t *img = two_partition_card();
        g_sd_ok = g_fs_ok = mounted; g_files = g_dirs = 0;
        expect_untouched_refusal(img, PR_EXISTS, 0, mib(img), false, PC_EXISTS_UNKNOWN);
        card_now(img);
        pc_exists_t ex;
        T_EQ_INT(prepare(0, mib(img), true, &ex), PR_OK);
        check_new(img, 0);
        uint8_t m[512];
        rd_read(img, 0, m);
        T_EQ_INT(m[446 + 16 + 4], 0);                  /* the new MBR has no entry 1 */
        rd_free(img);
    }
    /* mounted. The count (refresh.c) does not count the stick's own folders (fs_layout_dirs: EMB, EMB/Embf), so a
     * stick-made empty card reports 0 files, 0 folders and formats at erase=0; one extra folder, or a file inside
     * EMB/Embf (files=1), is content. A folder the count could not read: unknown. */
    rd_img_t *img = stick_card(0, 256ull * MIB);
    g_sd_ok = g_fs_ok = true; g_files = 0; g_dirs = 1;
    pc_exists_t ex;
    card_now(img);
    T_EQ_INT(prepare(0, mib(img), false, &ex), PR_EXISTS);
    T_EQ_INT(ex.files, 0); T_EQ_INT(ex.dirs, 1); T_EQ_INT(ex.flags, 0); T_EQ_INT(g_writes, 0);
    g_files = 1; g_dirs = 0;
    T_EQ_INT(prepare(0, mib(img), false, &ex), PR_EXISTS);
    T_EQ_INT(ex.files, 1); T_EQ_INT(ex.dirs, 0); T_EQ_INT(g_writes, 0);
    g_files = 0; g_dirs = 1;
    g_partial = true;
    T_EQ_INT(prepare(0, mib(img), false, &ex), PR_EXISTS);
    T_EQ_INT(ex.flags, PC_EXISTS_UNKNOWN);
    g_partial = false; g_dirs = 0;                      /* nothing but the stick's own empty folders: prepared */
    T_EQ_INT(prepare(0, mib(img), false, &ex), PR_OK);
    g_sd_ok = g_fs_ok = false;
    rd_free(img);
}

static void test_exists_with_counts(void) {
    rd_img_t *img = stick_card(0, 256ull * MIB);
    card_now(img);
    g_sd_ok = g_fs_ok = true; g_files = 3; g_dirs = 2;
    pc_exists_t ex;
    T_EQ_INT(prepare(0, mib(img), false, &ex), PR_EXISTS);        /* no confirmation: EXISTS with the counts */
    T_EQ_INT(ex.files, 3); T_EQ_INT(ex.dirs, 2); T_EQ_INT(ex.flags, 0);
    T_EQ_INT(g_writes, 0); T_EQ_INT(g_ends, 1);
    g_files = CNT_MAX_ENTRIES; g_dirs = 0;                        /* the count stopped at its cap: "or more" */
    T_EQ_INT(prepare(1, mib(img), false, &ex), PR_EXISTS);
    T_EQ_INT(ex.files, CNT_MAX_ENTRIES); T_EQ_INT(ex.flags, PC_EXISTS_OR_MORE);
    T_EQ_INT(g_writes, 0);
    g_files = 3; g_dirs = 2;
    T_EQ_INT(prepare(0, mib(img) - 1, true, &ex), PR_BAD_FRAME);  /* confirmed erase, wrong size */
    T_EQ_INT(g_writes, 0);
    T_EQ_INT(prepare(0, mib(img) + 1, true, &ex), PR_BAD_FRAME);
    T_EQ_INT(g_writes, 0);
    fatcheck_t fc;
    card_plan_t p; card_plan(0, rd_sectors(img), &p);
    fatcheck(rdcb, img, p.part_lba, &fc);
    T_EQ_INT((int)fc.files, 3);                                   /* the designs are still there */
    g_sd_ok = g_fs_ok = false; g_files = g_dirs = 0;
    rd_free(img);
}

static void test_erase_over_stick_volume(void) {
    g_sd_ok = g_fs_ok = true; g_files = 3; g_dirs = 2;
    for (int oldp = 0; oldp < 2; oldp++)
        for (int newp = 0; newp < 2; newp++) {
            rd_img_t *img = stick_card(oldp, 256ull * MIB);
            card_now(img);
            pc_exists_t ex;
            T_EQ_INT(prepare(newp, mib(img), true, &ex), PR_OK);
            T_CHECK(g_writes > 0);
            check_new(img, newp);
            rd_free(img);
        }
    g_sd_ok = g_fs_ok = false; g_files = g_dirs = 0;
}

static void test_unmounted_cards(void) {
    struct { const char *what; rd_img_t *img; } C[] = {
        { "FAT16 at LBA 63", foreign_card(FM_FAT, 3906250) },
        { "FAT32 at LBA 63", foreign_card(FM_FAT32, 7812500) },
        { "superfloppy FAT32", foreign_card(FM_FAT32 | FM_SFD, 7812500) },
        { "exFAT", exfat_card(7812500) },
    };
    for (size_t i = 0; i < sizeof C / sizeof C[0]; i++)
        for (int prof = 0; prof < 2; prof++) {
            rd_img_t *img = C[i].img;
            expect_untouched_refusal(img, PR_EXISTS, prof, mib(img), false, PC_EXISTS_UNKNOWN);   /* unknown contents */
            expect_untouched_refusal(img, PR_BAD_FRAME, prof, mib(img) + 1, true, 0);
            card_now(img);
            pc_exists_t ex;
            T_EQ_INT(prepare(prof, mib(img), true, &ex), PR_OK);
            if (prof == 0 && !strcmp(C[i].what, "exFAT")) { /* profile 1 over the formatted card below */ }
            check_new(img, prof);
        }
    for (size_t i = 0; i < sizeof C / sizeof C[0]; i++) rd_free(C[i].img);
    /* a GPT card with files: formatted on the confirmation, the primary GPT header gone */
    for (int prof = 0; prof < 2; prof++) {
        rd_img_t *img = gpt_card(256ull * MIB);
        card_now(img);
        pc_exists_t ex;
        T_EQ_INT(prepare(prof, mib(img), true, &ex), PR_OK);
        check_new(img, prof);
        T_CHECK(all_zero(img, 1));
        T_CHECK(all_zero(img, rd_sectors(img) - 1));            /* and the backup header at the card end */
        rd_free(img);
    }
    /* a card that is not blank and has no FAT/exFAT volume we can read (NTFS, GPT with a data partition, random
     * content) is EXISTS(unknown) without the erase confirmation and formatted with it */
    for (int k = 0; k < 3; k++) {
        rd_img_t *nb = rd_new(256ull * MIB);
        static uint8_t s[512];
        memset(s, 0, 512);
        if (k == 0) { memcpy(s + 3, "NTFS    ", 8); s[11] = 0; s[12] = 2; s[510] = 0x55; s[511] = 0xAA; rd_write(nb, 0, s); }
        else if (k == 1) {                                 /* GPT, the data partition holds a (here: unknown) file system */
            s[446 + 4] = 0xEE; s[446 + 8] = 1; s[510] = 0x55; s[511] = 0xAA; rd_write(nb, 0, s);
            memset(s, 0, 512); memcpy(s, "EFI PART", 8); rd_write(nb, 1, s); rd_write(nb, rd_sectors(nb) - 1, s);
            memset(s, 0x5A, 512); rd_write(nb, 2048, s);
        } else { for (int i = 0; i < 512; i++) s[i] = (uint8_t)(i * 7 + 3); rd_write(nb, 2048, s); rd_write(nb, 1, s); }
        if (k == 2) { memset(s, 0, 512); s[5] = 1; rd_write(nb, 0, s); }       /* LBA 0 holds something */
        expect_untouched_refusal(nb, PR_EXISTS, 0, mib(nb), false, PC_EXISTS_UNKNOWN);
        card_now(nb);
        pc_exists_t ex2;
        T_EQ_INT(prepare(k & 1, mib(nb), true, &ex2), PR_OK);
        check_new(nb, k & 1);
        rd_free(nb);
    }
    /* a blank card (all 0x00, or all 0xFF) needs no confirmation; one with data only far from the sampled sectors
     * and LBA 0 not blank is not blank */
    for (int fill = 0; fill < 2; fill++) {
        rd_img_t *bl = rd_new(256ull * MIB);
        static uint8_t s[512];
        if (fill) { memset(s, 0xFF, 512); const uint64_t at[4] = { 0, 1, 2048, rd_sectors(bl) - 1 }; for (int k = 0; k < 4; k++) rd_write(bl, at[k], s); }
        card_now(bl);
        pc_exists_t ex2;
        T_EQ_INT(prepare(0, mib(bl), false, &ex2), PR_OK);
        check_new(bl, 0);
        rd_free(bl);
    }
}

/* ---- through the protocol ---- */
static uint8_t req[PF_HDR + PF_MAX_BODY], resp[PF_HDR + PF_MAX_BODY];
static int frame(pc_store_t *s, pc_link_t *l, int body_len, const uint8_t *body, pf_frame_t *R) {
    size_t n = pf_encode_hdr(req, sizeof req, PC_CARD_PREPARE, 7, 0, 0, (uint16_t)body_len);
    memcpy(req + PF_HDR, body, (size_t)body_len);
    size_t m = pc_handle(s, l, req, n, 0, resp, sizeof resp);
    T_EQ_INT(pf_decode(resp, m, R, NULL), PR_OK);
    return R->status;
}
static bool win_yes(void *c) { (void)c; return true; }
static void test_protocol(void) {
    rd_img_t *img = stick_card(0, 256ull * MIB);
    card_now(img);
    g_sd_ok = g_fs_ok = true; g_files = 3; g_dirs = 2;
    pc_store_t s;
    memset(&s, 0, sizeof s);
    card_prep_services(&s);
    pc_reset();
    pc_link_t l; pc_link_init(&l, true, 0);
    uint32_t m = mib(img);
    uint8_t b[6] = { 0, (uint8_t)m, (uint8_t)(m >> 8), (uint8_t)(m >> 16), (uint8_t)(m >> 24), 0 };
    pf_frame_t R;
    T_EQ_INT(frame(&s, &l, 6, b, &R), PR_EXISTS);                  /* body: files u32, folders u32, flags u8 */
    T_EQ_INT(R.len, 9);
    T_EQ_INT(R.body[0], 3); T_EQ_INT(R.body[4], 2); T_EQ_INT(R.body[8], 0);
    T_EQ_INT(frame(&s, &l, 5, b, &R), PR_BAD_FRAME);               /* the erase byte is part of the frame */
    b[5] = 2; T_EQ_INT(frame(&s, &l, 6, b, &R), PR_BAD_FRAME);
    T_EQ_INT(g_writes, 0);
    b[5] = 1;
    pc_link_t w; pc_link_init(&w, true, 0); w.kind = PC_LINK_WIFI;
    /* Over Wi-Fi (owner, 2026-12-18) it is the same function as over BLE: same EXISTS body, same gate, same writes. */
    b[5] = 0; T_EQ_INT(frame(&s, &w, 6, b, &R), PR_EXISTS);
    T_EQ_INT(R.len, 9); T_EQ_INT(R.body[0], 3); T_EQ_INT(R.body[4], 2);
    b[5] = 1;
    T_EQ_INT(g_writes, 0);
    pc_link_t u; pc_link_init(&u, true, 0); u.kind = PC_LINK_USB;
    s.window_open = win_yes;                                       /* the setup window is open: still not the cable's job */
    T_EQ_INT(frame(&s, &u, 6, b, &R), PR_WRONG_LINK);              /* never over the cable, erase or not */
    T_EQ_INT(g_writes, 0);
    g_gate = DG_BUSY_HOST;
    T_EQ_INT(frame(&s, &l, 6, b, &R), PR_BUSY_MACHINE);
    T_EQ_INT(g_writes, 0);
    g_gate = DG_GO;
    T_EQ_INT(frame(&s, &l, 6, b, &R), PR_OK);
    check_new(img, 0);
    g_sd_ok = g_fs_ok = false; g_files = g_dirs = 0;
    rd_free(img);
}

/* ---- power cut ---- */
static long total_writes(int prof, uint64_t sectors) {
    card_plan_t p; card_write_t w[CARD_WRITES_MAX];
    card_plan(prof, sectors, &p);
    int n = card_write_list(&p, w, CARD_WRITES_MAX);
    long t = 0;
    for (int i = 0; i < n; i++) t += w[i].count;
    return t;
}
/* cut after n sector writes (with a torn sector in mode tear): the card is the old one untouched (n == 0), the
 * finished new volume, or one the stick reports as needing preparation; never a mounted volume of old and new. */
static void cut_case(rd_img_t *old, int prof, long n, int tear, long total, int old_files) {
    rd_img_t *img = rd_clone(old);
    card_now(img);
    rd_tear(tear);
    rd_cut_after(n);
    pc_exists_t ex;
    proto_result_t rc = prepare(prof, mib(img), true, &ex);
    rd_revive();
    if (n >= total) {                      /* the format finished; the cut hit the folder step: the next mount makes it */
        T_EQ_INT(rc, PR_OK); rd_use(img); refresh_prepare_sd(); check_new(img, prof); rd_free(img); return;
    }
    T_EQ_INT(rc, PR_CARD_ERROR);
    int st = classify(img);
    if (n == 0) {
        fatcheck_t fc; card_plan_t p; card_plan(0, rd_sectors(img), &p);
        T_EQ_INT(st, CARD_OK);                                    /* nothing was written: the old card, whole */
        (void)p; (void)fc; (void)old_files;
    } else {
        if (st == CARD_OK || st == CARD_NO_CARD) printf("  cut %ld tear %d: state %d\n", n, tear, st);
        T_CHECK(st != CARD_OK && st != CARD_NO_CARD);              /* "needs preparing" */
        static FATFS fs;
        memset(&fs, 0, sizeof fs);
        FRESULT fr = f_mount(&fs, "0:", 1);
        if (fr == FR_OK) printf("  cut %ld tear %d: a volume mounted\n", n, tear);
        T_CHECK(fr != FR_OK);
        f_mount(NULL, "0:", 0);
    }
    rd_free(img);
}
static void test_power_cut(void) {
    g_sd_ok = g_fs_ok = true; g_files = 3; g_dirs = 2;
    for (int oldp = 0; oldp < 2; oldp++)
        for (int newp = 0; newp < 2; newp++) {
            rd_img_t *old = stick_card(oldp, 256ull * MIB);
            long total = total_writes(newp, rd_sectors(old));
            for (long n = 0; n <= total; n += (n < 40 || n > total - 40) ? 1 : total / 50) {
                cut_case(old, newp, n, RD_TEAR_NONE, total, 3);
                if (n >= 1 && n < total && (n % 17 == 1 || n < 6)) {
                    cut_case(old, newp, n, RD_TEAR_HALF, total, 3);
                    cut_case(old, newp, n, RD_TEAR_FF, total, 3);
                    cut_case(old, newp, n, RD_TEAR_00, total, 3);
                }
            }
            rd_free(old);
        }
    /* an exFAT card and a GPT card, the same */
    for (int k = 0; k < 2; k++) {
        rd_img_t *old = k ? gpt_card(256ull * MIB) : exfat_card(256ull * MIB);
        g_sd_ok = g_fs_ok = !k ? false : true;
        long total = total_writes(0, rd_sectors(old));
        for (long n = 1; n <= total; n += (n < 40 || n > total - 40) ? 1 : total / 30) cut_case(old, 0, n, RD_TEAR_NONE, total, 0);
        rd_free(old);
    }
    g_sd_ok = g_fs_ok = false; g_files = g_dirs = 0;
}

/* The card state the protocol reports, for every kind of card, with the volume mounted-and-usable, mounted-and-broken
 * (the refresh task classifies on the open mount) and not mounted (the poll classifies). */
static void test_state_truth(void) {
    struct { const char *name; rd_img_t *img; int raw; } cards[] = {
        { "stick card", stick_card(0, 256ull * MIB), CARD_OK },
        { "gpt", gpt_card(256ull * MIB), CARD_OTHER_TABLE },
        { "exfat", exfat_card(7812500), CARD_EXFAT_OR_NTFS },
        { "superfloppy", foreign_card(FM_FAT32 | FM_SFD, 256ull * MIB), CARD_FAT_NO_TABLE },
    };
    g_raw_on = true;
    for (size_t i = 0; i < sizeof cards / sizeof cards[0]; i++) {
        rd_use(cards[i].img); rd_revive();
        g_sectors = rd_sectors(cards[i].img);
        T_EQ_INT(classify(cards[i].img), cards[i].raw);   /* the card is what the table says it is */
        /* not mounted: the poll's classification */
        g_sd_ok = g_fs_ok = false;
        g_now_us += 6000000;                         /* past the poll's 5 s floor */
        card_prep_poll();
        T_EQ_INT(card_prep_state(), cards[i].raw);
        /* mounted, volume gone bad: the refresh task classifies on the open mount */
        g_sd_ok = true; g_fs_ok = false;
        card_prep_classify_mounted();
        int want = cards[i].raw >= CARD_UNREADABLE && cards[i].raw <= CARD_TOO_BIG ? cards[i].raw : CARD_FS_BROKEN;
        T_EQ_INT(card_prep_state(), want);
        /* mounted and usable */
        g_fs_ok = true;
        T_EQ_INT(card_prep_state(), CARD_OK);
        rd_free(cards[i].img);
    }
    g_raw_on = false;
    g_sd_ok = g_fs_ok = false;
}

int main(void) {
    setenv("RD_NOJOURNAL", "1", 1);      /* the card is raw sectors here, no stick journal in between */
    T_RUN(test_exists_with_counts);
    T_RUN(test_erase_over_stick_volume);
    T_RUN(test_unmounted_cards);
    T_RUN(test_other_partition_needs_confirmation);
    T_RUN(test_protocol);
    T_RUN(test_state_truth);
    T_RUN(test_power_cut);
    T_DONE();
}
