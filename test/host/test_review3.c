/* Review-3 proofs (P1..P5), kept as regression tests: each failed on f016c88. */
#include <stdlib.h>
#include "fatcheck.h"
#include "fcommit.h"
#include "ff.h"
#include "fsio.h"
#include "fsops.h"
#include "ramdisk.h"
#include "t.h"

static FATFS s_fs;
static void mount(void) { memset(&s_fs, 0, sizeof s_fs); T_CHECK(f_mount(&s_fs, "0:", 1) == FR_OK); }
static void unmount(void) { f_mount(NULL, "0:", 0); }
static void rdcb(void *ctx, uint64_t lba, uint8_t out[512]) { rd_read((const rd_img_t *)ctx, lba, out); }
static void put(const char *path, const uint8_t *p, size_t n) {
    FIL f; UINT w; char a[300]; snprintf(a, sizeof a, "0:/%s", path);
    T_CHECK(f_open(&f, a, FA_CREATE_ALWAYS | FA_WRITE) == FR_OK);
    if (n) T_CHECK(f_write(&f, p, (UINT)n, &w) == FR_OK && w == n);
    T_CHECK(f_close(&f) == FR_OK);
}
static int count_prefix(const char *dir, const char *pre) {
    FF_DIR d; FILINFO fi; int n = 0; char a[300]; snprintf(a, sizeof a, "0:/%s", dir);
    if (f_opendir(&d, a) != FR_OK) return 0;
    while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) if (!strncasecmp(fi.fname, pre, strlen(pre))) n++;
    f_closedir(&d);
    return n;
}
static int count_entries(const char *dir) {
    FF_DIR d; FILINFO fi; int n = 0; char a[300]; snprintf(a, sizeof a, "0:/%s", dir);
    if (f_opendir(&d, a) != FR_OK) return -1;
    while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) n++;
    f_closedir(&d);
    return n;
}

/* FAT32, 512 B clusters (16 slots per folder cluster), garbage dir entries in the free data area. */
static rd_img_t *fresh(void) {
    rd_img_t *img = rd_new(131072);
    rd_use(img); rd_revive();
    uint8_t g[512];
    for (int k = 0; k < 16; k++) { uint8_t *e = g + 32 * k; memset(e, 0, 32); memcpy(e, "GARBAGE JEF", 11); e[11] = 0x20; e[26] = 3; e[28] = 0; e[29] = 2; }
    for (uint64_t l = 2050; l < 4000; l++) rd_write(img, l, g);
    MKFS_PARM opt = { .fmt = (BYTE)(FM_FAT32 | FM_SFD), .n_fat = 2, .au_size = 512 };
    static uint8_t work[4096];
    T_CHECK(f_mkfs("0:", &opt, work, sizeof work) == FR_OK);
    mount();
    T_CHECK(f_mkdir("0:/EMB") == FR_OK && f_mkdir("0:/EMB/Embf") == FR_OK && f_mkdir("0:/.hooploop") == FR_OK);
    T_CHECK(f_mkdir("0:/A") == FR_OK && f_mkdir("0:/B") == FR_OK);
    return img;
}

/* P1: replace with a 0-byte file. Cut at every write; after recovery no ~HL file may remain. */
static uint8_t s_old[1500];
static int p1_op(void) {
    fc_up_t *u;
    int rc = fc_begin("EMB/Embf", "Rose.JEF", &u);
    if (rc) return rc;
    rc = fc_close(u);
    if (rc) { fc_abort(u); return rc; }
    bool rep;
    return fc_commit(u, "Rose.JEF", true, 1765000000, &rep);
}
static void p1_zero_byte_replace_n(int fill) {
    for (size_t i = 0; i < sizeof s_old; i++) s_old[i] = (uint8_t)(i * 7 + 1);
    rd_img_t *b = fresh();
    for (int i = 0; i < fill; i++) { char p[64]; snprintf(p, sizeof p, "EMB/Embf/SHORT%02d.JEF", i); put(p, s_old, 10); }
    put("EMB/Embf/Rose.JEF", s_old, sizeof s_old);
    unmount();
    rd_img_t *img = rd_clone(b); rd_use(img); rd_revive(); mount(); rd_reset_count();
    T_EQ_INT(p1_op(), FS_OK);
    long total = rd_writes();
    unmount(); rd_free(img);
    int left = 0, bad = 0;
    for (long k = 0; k <= total; k++) {
        img = rd_clone(b); rd_use(img); rd_revive(); mount(); rd_reset_count();
        rd_cut_after(k);
        (void)p1_op();
        unmount(); rd_revive(); mount();
        T_EQ_INT(fc_recover(), FS_OK);
        int n = count_prefix("EMB/Embf", "~HL");
        FILINFO fi;
        bool has = f_stat("0:/EMB/Embf/Rose.JEF", &fi) == FR_OK;
        if (n) { left++; printf("  P1 cut=%ld/%ld: %d ~HL file(s) left after recovery, target present=%d size=%lu\n", k, total, n, (int)has, has ? (unsigned long)fi.fsize : 0ul); }
        if (!has) bad++;
        unmount(); rd_free(img);
    }
    printf("  P1 fill=%d: %d of %ld cut points leave a ~HL file; %d leave no target\n", fill, left, total + 1, bad);
    T_EQ_INT(left, 0);
    rd_free(b);
}
static void p1_zero_byte_replace(void) { for (int f = 0; f <= 14; f++) p1_zero_byte_replace_n(f); }

/* P2: a cross-folder move, cut at every write, then fc_recover. Two entries on one chain afterwards = a cross-link.
 * On f016c88 MOVE was a plain f_rename with no record (the proof called f_rename); it now goes through fc_relink,
 * the journaled primitive fs_move uses. */
static void p2_move_crosslink(void) {
    rd_img_t *b = fresh();
    put("A/장미 Rose design long name.JEF", s_old, sizeof s_old);
    unmount();
    rd_img_t *img = rd_clone(b); rd_use(img); rd_revive(); mount(); rd_reset_count();
    T_EQ_INT(fc_relink("A", "장미 Rose design long name.JEF", "B", "장미 Rose design long name.JEF"), FS_OK);
    long total = rd_writes();
    unmount(); rd_free(img);
    int xl = 0;
    for (long k = 0; k <= total; k++) {
        img = rd_clone(b); rd_use(img); rd_revive(); mount(); rd_reset_count();
        rd_cut_after(k);
        (void)fc_relink("A", "장미 Rose design long name.JEF", "B", "장미 Rose design long name.JEF");
        unmount(); rd_revive(); mount();
        (void)fc_recover();
        unmount();
        fatcheck_t fc; fatcheck(rdcb, img, 0, &fc);
        if (fc.crosslinks) { xl++; printf("  P2 cut=%ld/%ld: %d crosslink(s): %s\n", k, total, fc.crosslinks, fc.first_error); }
        rd_free(img);
    }
    T_EQ_INT(xl, 0);
    rd_free(b);
}

/* P3: move a file into a folder whose cluster is exactly full (no free slot, no end mark): FatFs links a new cluster
 * (FAT written) before zeroing it. Cut at every write: garbage entries / cross-links? (fc_relink, as P2.) */
static void p3_move_into_full_folder(void) {
    rd_img_t *b = fresh();
    /* B: "." ".." + 14 SFN files = 16 slots = one full 512 B cluster */
    for (int i = 0; i < 14; i++) { char p[64]; snprintf(p, sizeof p, "B/SHORT%02d.JEF", i); put(p, s_old, 10); }
    put("A/ROSE.JEF", s_old, sizeof s_old);
    unmount();
    rd_img_t *img = rd_clone(b); rd_use(img); rd_revive(); mount(); rd_reset_count();
    T_EQ_INT(fc_relink("A", "ROSE.JEF", "B", "ROSE.JEF"), FS_OK);
    long total = rd_writes();
    int n_ok = count_entries("B");
    unmount(); rd_free(img);
    int bad = 0;
    for (long k = 0; k <= total; k++) {
        img = rd_clone(b); rd_use(img); rd_revive(); mount(); rd_reset_count();
        rd_cut_after(k);
        (void)fc_relink("A", "ROSE.JEF", "B", "ROSE.JEF");
        unmount(); rd_revive(); mount();
        (void)fc_recover();
        int n = count_entries("B"), g = count_prefix("B", "GARBAGE");
        unmount();
        fatcheck_t fc; fatcheck(rdcb, img, 0, &fc);
        if (fc.errors || g || n > n_ok) { bad++; printf("  P3 cut=%ld/%ld: entries in B=%d (uncut %d), GARBAGE=%d, fatcheck errors=%d crosslinks=%d %s\n", k, total, n, n_ok, g, fc.errors, fc.crosslinks, fc.first_error); }
        rd_free(img);
    }
    T_EQ_INT(bad, 0);
    rd_free(b);
}

/* P4: the reserved-name test, in any case (FAT looks names up case-insensitively). */
static void p4_reserved_case(void) {
    T_CHECK(fc_reserved_name("~HL0001A.NEW"));
    T_CHECK(fc_reserved_name("~hl0001a.new"));      /* FAT: the same entry */
    T_CHECK(fc_reserved_name("~HL0001A.new"));
    T_CHECK(fc_reserved_name("~hl0001a.new. "));    /* FAT drops trailing dots and spaces: the same entry */
    T_CHECK(fc_reserved_name("~Hl00aBc~Rose.jef"));   /* a parked old file */
    T_CHECK(!fc_reserved_name("~HL0001A.NEWS"));
    T_CHECK(!fc_reserved_name("~HL0001.NEW"));
    T_CHECK(!fc_reserved_name("x~HL0001A.NEW"));
}

/* P5: a GROW.JNL that outlived its grow phase (rec_drop(REC_G) failed and fc_begin went on: its result is ignored).
 * The next fc_recover zeroes every folder cluster past the recorded count, whatever now lives there. */
static uint32_t crc32b(uint32_t c, const uint8_t *p, size_t n) {
    c = ~c;
    while (n--) { c ^= *p++; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1))); }
    return ~c;
}
static void p5_stale_grow_record(void) {
    rd_img_t *b = fresh();
    for (int i = 0; i < 14; i++) { char p[64]; snprintf(p, sizeof p, "B/SHORT%02d.JEF", i); put(p, s_old, 10); }
    /* the folder B is one full cluster: count 1. A G record says "B had 1 cluster before it grew". */
    uint8_t r[64]; size_t n = 0;
    memcpy(r, "HLJ1", 4); n = 4; r[n++] = 'G'; r[n++] = 1; r[n++] = 0; r[n++] = 0; r[n++] = 0;
    r[n++] = 1; r[n++] = 0; r[n++] = 'B'; r[n++] = 0; r[n++] = 0;
    uint32_t c = crc32b(0, r, n);
    for (int i = 0; i < 4; i++) r[n++] = (uint8_t)(c >> (8 * i));
    put(".hooploop/GROW.JNL", r, n);
    /* later: a design lands in B (by a send, or by the machine): it goes into B's second cluster */
    put("B/MY DESIGN.JEF", s_old, sizeof s_old);
    FILINFO fi;
    T_CHECK(f_stat("0:/B/MY DESIGN.JEF", &fi) == FR_OK);
    unmount();
    mount();                                      /* the next mount: recovery runs */
    T_EQ_INT(fc_recover(), FS_OK);
    bool still = f_stat("0:/B/MY DESIGN.JEF", &fi) == FR_OK;
    printf("  P5: after recovery with a stale GROW.JNL, B/MY DESIGN.JEF present=%d\n", (int)still);
    T_CHECK(still);
    unmount();
    fatcheck_t fc; fatcheck(rdcb, b, 0, &fc);
    printf("  P5: lost clusters=%u errors=%d\n", fc.lost, fc.errors);
    rd_free(b);
}

int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    fsio_set_root("0:");
    fc_init(".hooploop");
    T_RUN(p4_reserved_case);
    T_RUN(p1_zero_byte_replace);
    T_RUN(p2_move_crosslink);
    T_RUN(p3_move_into_full_folder);
    T_RUN(p5_stale_grow_record);
    T_DONE();
}
