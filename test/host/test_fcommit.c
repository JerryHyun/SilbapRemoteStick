/* The file commit (main/fcommit.c) on the real FatFs (ESP-IDF components/fatfs, this project's options) over a RAM
 * disk that loses power after any chosen sector write (ff/ramdisk.c). For a send of a new file, a replace, and an
 * abort, on FAT32 and FAT16, with the folder's entries laid out so the temp, the old and the new entries fall in the
 * same and in different directory sectors, the power is cut at EVERY sector write of the operation; after each cut the
 * next boot is simulated (fresh mount, fc_recover) and the invariant is checked:
 *   - the volume is structurally sound (test/host/fatcheck.c): no cross-linked cluster, every chain matches its size;
 *   - the target name holds exactly one intact file: the old content or the new one (a new-file send: none or new),
 *     never neither for a replace, never a mixture;
 *   - every other file is untouched; no work name (~HLxxxxx.NEW, ~HLxxxxx~NAME) is left.
 * Recovery itself is then cut at each of its writes and recovered again (a cut during the next boot). Run with each
 * cut a torn sector too (RD_TEAR, the long tests): the metadata journal makes every one of them a whole one. */
#include <stdlib.h>
#include "fatcheck.h"
#include "fcommit.h"
#include "ff.h"
#include "fsio.h"
#include "fsops.h"
#include "ramdisk.h"
#include "t.h"

static FATFS s_fs;
#define DIRP "EMB/Embf"
static const char *TARGET = "장미 Rose design long name.JEF";
static uint8_t s_old[1500], s_new[2600];
static size_t s_nl = sizeof s_new, s_ol = sizeof s_old;               /* the new file's length: larger, smaller, or 0 (review-3 I1) */

static void rdcb(void *ctx, uint64_t lba, uint8_t out[512]) { rd_read((const rd_img_t *)ctx, lba, out); }

static void mount(void) {
    memset(&s_fs, 0, sizeof s_fs);
    T_CHECK(f_mount(&s_fs, "0:", 1) == FR_OK);
}
static void unmount(void) { f_mount(NULL, "0:", 0); }   /* drops FatFs's state without writing: a power cut */

static void put(const char *path, const uint8_t *p, size_t n) {
    FIL f; UINT w;
    char a[300]; snprintf(a, sizeof a, "0:/%s", path);
    T_CHECK(f_open(&f, a, FA_CREATE_ALWAYS | FA_WRITE) == FR_OK);
    T_CHECK(f_write(&f, p, (UINT)n, &w) == FR_OK && w == n);
    T_CHECK(f_close(&f) == FR_OK);
}
/* 1 = equals p, 0 = absent, -1 = present with other bytes. */
static int is(const char *path, const uint8_t *p, size_t n) {
    FIL f; UINT r;
    char a[300]; snprintf(a, sizeof a, "0:/%s", path);
    if (f_open(&f, a, FA_READ) != FR_OK) return 0;
    uint8_t *b = malloc(n + 16);
    FRESULT fr = f_read(&f, b, (UINT)n + 16, &r);
    f_close(&f);
    int ok = fr == FR_OK && r == n && !memcmp(b, p, n);
    free(b);
    return ok ? 1 : -1;
}
static int count_prefix(const char *dir, const char *pre) {
    FF_DIR d; FILINFO fi; int n = 0;
    char a[300]; snprintf(a, sizeof a, "0:/%s", dir);
    if (f_opendir(&d, a) != FR_OK) return 0;
    while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) if (!strncmp(fi.fname, pre, strlen(pre))) n++;
    f_closedir(&d);
    return n;
}

static char s_filler[40][64];
static uint8_t s_fill_bytes[40][700];
static int s_nfill;

/* A fresh volume: FAT32 (64 MiB, 512 B clusters) or FAT16 (32 MiB, 2 KiB clusters), the folder, `fill` long-named
 * files before the target, the old target (replace), and `after` more files after it. */
static int s_nsfn;
static rd_img_t *base(bool fat32, int fill, bool with_old) {
    rd_img_t *img = rd_new(fat32 ? 131072 : 65536);
    rd_use(img);
    rd_revive();
    /* Free clusters are not zero on a used card: fill the first data area with plausible directory entries (a file
     * "GARBAGE.JEF" on cluster 3), so a folder that grows into a cluster and is cut before FatFs zeroes it shows up
     * as extra files or a cross-link in the check. */
    uint8_t g[512];
    for (int k = 0; k < 16; k++) {
        uint8_t *e = g + 32 * k;
        memset(e, 0, 32);
        memcpy(e, "GARBAGE JEF", 11);
        e[11] = 0x20; e[26] = 3; e[28] = 0; e[29] = 2;
    }
    for (uint64_t l = 150; l < 750; l++) rd_write(img, l, g);       /* FAT16 data area starts near 161 */
    for (uint64_t l = 2050; l < 2650; l++) rd_write(img, l, g);     /* FAT32 data area starts near 2080 */
    MKFS_PARM opt = { .fmt = (BYTE)((fat32 ? FM_FAT32 : FM_FAT) | FM_SFD), .n_fat = 2, .au_size = fat32 ? 512 : 2048 };
    static uint8_t work[4096];
    T_CHECK(f_mkfs("0:", &opt, work, sizeof work) == FR_OK);
    mount();
    T_CHECK(f_mkdir("0:/EMB") == FR_OK && f_mkdir("0:/EMB/Embf") == FR_OK && f_mkdir("0:/.hooploop") == FR_OK);
    s_nfill = fill;
    for (int i = 0; i < fill; i++) {
        snprintf(s_filler[i], sizeof s_filler[i], DIRP "/filler design number %02d.jef", i);
        for (size_t k = 0; k < sizeof s_fill_bytes[i]; k++) s_fill_bytes[i][k] = (uint8_t)(i * 31 + k);
        put(s_filler[i], s_fill_bytes[i], sizeof s_fill_bytes[i]);
    }
    /* 8.3-named fillers (one slot each) tune the folder to end exactly at a cluster boundary, with no free slot
     * and so no end-of-folder mark (0x00) left in it: then a cut while FatFs stretches the folder would expose the
     * new cluster's old bytes, unless FatFs zeroes it before it links it. */
    for (int i = 0; i < s_nsfn; i++) {
        char p[64]; snprintf(p, sizeof p, DIRP "/SHORT%02d.JEF", i);
        put(p, s_fill_bytes[0], 10);
    }
    if (with_old) put(DIRP "/장미 Rose design long name.JEF", s_old, s_ol);
    unmount();
    return img;
}

enum { OP_NEW, OP_REPLACE, OP_ABORT };

static void crc_cb(uint32_t *c, const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++) { *c ^= p[i]; for (int k = 0; k < 8; k++) *c = (*c >> 1) ^ (0xEDB88320u & (0u - (*c & 1))); }
}

/* The send as store_fs runs it: begin, 16 KiB-or-less writes, close, read back and check, commit. FS_OK only when
 * it finished. */
static int op(int kind) {
    fc_up_t *u;
    int rc = fc_begin(DIRP, TARGET, &u);
    if (rc) return rc;
    for (size_t off = 0; off < s_nl && !rc; off += 1000)
        rc = fc_write(u, s_new + off, s_nl - off < 1000 ? s_nl - off : 1000);
    if (!rc) rc = fc_close(u);
    if (!rc) {
        fsio_file_t *f;
        rc = fc_open_temp(u, &f);
        if (!rc) {
            uint8_t b[512]; size_t got; uint32_t c = ~0u, want = ~0u; size_t total = 0;
            while (!(rc = fsio_read(f, b, sizeof b, &got)) && got) { crc_cb(&c, b, got); total += got; }
            fsio_close(f);
            crc_cb(&want, s_new, s_nl);
            if (!rc && (c != want || total != s_nl)) rc = FS_EIO;
        }
    }
    if (rc || kind == OP_ABORT) { fc_abort(u); return rc ? rc : FS_OK; }
    bool rep = false;
    rc = fc_commit(u, TARGET, kind == OP_REPLACE, 1765000000, &rep);
    if (rc == FS_EEXIST) fc_abort(u);
    return rc;
}

static int s_runs, s_grew;

/* Clusters in the folder's chain (FAT32/16 via FatFs's own FAT reader: f_lseek over a directory is not offered, so
 * count by reading the FAT from the image). */
static int dir_clusters(const char *dir) {
    FF_DIR d;
    char a[300]; snprintf(a, sizeof a, "0:/%s", dir);
    if (f_opendir(&d, a) != FR_OK) return -1;
    DWORD c = d.obj.sclust;
    f_closedir(&d);
    uint8_t b[512];
    rd_read(rd_current(), 0, b);
    uint32_t rsvd = b[14] | b[15] << 8;
    bool f32 = (b[22] | b[23] << 8) == 0;
    int n = 0;
    while (c >= 2 && c < 0x0FFFFFF0 && n < 1000) {
        n++;
        uint64_t off = (uint64_t)c * (f32 ? 4 : 2);
        rd_read(rd_current(), rsvd + off / 512, b);
        c = f32 ? (b[off % 512] | b[off % 512 + 1] << 8 | b[off % 512 + 2] << 16 | (uint32_t)b[off % 512 + 3] << 24) & 0x0FFFFFFF
                : (DWORD)(b[off % 512] | b[off % 512 + 1] << 8);
        if (!f32 && c >= 0xFFF8) break;
    }
    return n;
}

/* The invariant after recovery. done: the operation returned FS_OK before the cut. */
static void check(int kind, bool with_old, bool done, const char *where) {
    rd_img_t *img = rd_current();
    fatcheck_t fc;
    fatcheck(rdcb, img, 0, &fc);
    if (fc.errors) printf("  %s: fatcheck %d error(s): %s\n", where, fc.errors, fc.first_error);
    if (getenv("FC_DEBUG")) printf("  %s: files=%u dirs=%u lost=%u fatdiff=%d\n", where, fc.files, fc.dirs, fc.lost, fc.fat_copy_diff);
    T_EQ_INT(fc.errors, 0);
    T_EQ_INT(fc.crosslinks, 0);
    mount();
    int t = is(DIRP "/장미 Rose design long name.JEF", s_new, s_nl);
    int o = is(DIRP "/장미 Rose design long name.JEF", s_old, s_ol);
    bool ok;
    if (kind == OP_ABORT) ok = with_old ? o == 1 : t == 0;
    else if (kind == OP_REPLACE && with_old) ok = done ? t == 1 : (t == 1 || o == 1);
    else ok = done ? t == 1 : (t == 1 || t == 0);
    if (!ok) printf("  %s: target new=%d old=%d done=%d\n", where, t, o, (int)done);
    T_CHECK(ok);
    for (int i = 0; i < s_nfill; i++) T_EQ_INT(is(s_filler[i], s_fill_bytes[i], sizeof s_fill_bytes[i]), 1);
    T_EQ_INT(count_prefix(DIRP, FC_TEMP_PREFIX), 0);
    unmount();
}

/* One configuration: every cut point of the operation, then every cut point of the recovery after it. */
static void sweep(bool fat32, int fill, int kind) {
    bool with_old = kind != OP_NEW;
    int runs0 = s_runs;
    rd_img_t *b = base(fat32, fill, with_old);
    /* the uncut run: how many sector writes the operation makes */
    rd_img_t *img = rd_clone(b);
    rd_use(img); rd_revive(); mount(); rd_reset_count();
    int c0 = dir_clusters(DIRP);
    T_EQ_INT(op(kind), FS_OK);
    long total = rd_writes();
    if (dir_clusters(DIRP) > c0) s_grew++;
    unmount();
    char where[96];
    snprintf(where, sizeof where, "%s fill=%d kind=%d uncut", fat32 ? "FAT32" : "FAT16", fill, kind);
    check(kind, with_old, true, where);
    rd_free(img);
    for (long k = 0; k <= total; k++) {
        img = rd_clone(b);
        rd_use(img); rd_revive(); mount(); rd_reset_count();
        rd_cut_after(k);
        int rc = op(kind);
        bool done = rc == FS_OK && !rd_dead();
        unmount();
        rd_revive();
        /* the next boot, with its own cut points: recovery cut at j, then recovered again in full */
        rd_img_t *after = rd_clone(img);
        mount(); rd_reset_count();
        T_EQ_INT(fc_recover(), FS_OK);
        long rw = rd_writes();
        unmount();
        snprintf(where, sizeof where, "%s fill=%d kind=%d cut=%ld/%ld", fat32 ? "FAT32" : "FAT16", fill, kind, k, total);
        check(kind, with_old, done, where);
        s_runs++;
        /* every recovery write when there are few; a long recovery (zeroing a grown folder, removing placeholders)
         * is cut at its first and last 12 writes and at 24 points spread over the rest */
        for (long j = 0; j < rw; j += (rw <= 48 || j < 12 || j >= rw - 12) ? 1 : (rw / 24 > 1 ? rw / 24 : 1)) {
            rd_img_t *r2 = rd_clone(after);
            rd_use(r2); rd_revive(); mount(); rd_reset_count();
            rd_cut_after(j);
            (void)fc_recover();
            unmount(); rd_revive();
            mount();
            T_EQ_INT(fc_recover(), FS_OK);
            unmount();
            snprintf(where, sizeof where, "%s fill=%d kind=%d cut=%ld recut=%ld", fat32 ? "FAT32" : "FAT16", fill, kind, k, j);
            check(kind, with_old, done, where);
            s_runs++;
            rd_free(r2);
        }
        rd_free(after);
        rd_free(img);
    }
    rd_free(b);
    printf("  %s fill=%d+%d kind=%d new=%zu B: %ld writes, %d cut runs\n", fat32 ? "FAT32" : "FAT16", fill, s_nsfn, kind,
           s_nl, total, s_runs - runs0);
}

static void test_sweeps(void) {
    for (size_t i = 0; i < sizeof s_old; i++) s_old[i] = (uint8_t)(i * 7 + 1);
    for (size_t i = 0; i < sizeof s_new; i++) s_new[i] = (uint8_t)(i * 13 + 5);
    /* {long-named fillers, 8.3 fillers} per FAT type: plain layouts, and layouts that fill the folder's cluster
     * exactly (FAT32 here: 512-byte clusters = 16 slots; FAT16: 2 KiB = 64 slots) before the temp or the new name. */
    static const int cfg[2][8][2] = {
        { {0, 0}, {1, 0}, {3, 0}, {13, 0}, {15, 1}, {15, 2}, {14, 1}, {14, 2} },   /* FAT16 */
        { {0, 0}, {1, 0}, {3, 0}, {4, 0}, {13, 0}, {3, 1}, {3, 2}, {2, 1} },       /* FAT32 */
    };
    /* FC_SHARD=i/n runs every n-th sweep from i (the full sweep takes minutes; shards run in parallel) */
    int si = 0, sn = 1;
    const char *sh = getenv("FC_SHARD");
    if (sh && sscanf(sh, "%d/%d", &si, &sn) != 2) { si = 0; sn = 1; }
    int idx = 0;
    for (int f32 = 0; f32 < 2; f32++)
        for (int ci = 0; ci < 8; ci++)
            for (int kind = OP_NEW; kind <= OP_ABORT; kind++, idx++) {
                if (idx % sn != si) continue;
                s_nsfn = cfg[f32][ci][1];
                sweep(f32, cfg[f32][ci][0], kind);
            }
    /* Replace with a smaller file and with an empty one (and an empty new file over an empty old one), on layouts
     * where the entries share a sector and where they do not. An empty file has no cluster: recovery must tell the
     * new from the old by identity (review-3 I1: a ~HLxxxxx.OLD was left behind). */
    static const int zcfg[][3] = { {1, 0, 0}, {1, 3, 0}, {1, 13, 0}, {1, 3, 2}, {0, 1, 0}, {0, 15, 1} };
    static const size_t lens[] = { 700, 0 };
    for (size_t z = 0; z < sizeof zcfg / sizeof zcfg[0]; z++)
        for (size_t li = 0; li < 2; li++, idx++) {
            if (idx % sn != si) continue;
            s_nsfn = zcfg[z][2];
            s_nl = lens[li];
            sweep(zcfg[z][0], zcfg[z][1], OP_REPLACE);
            sweep(zcfg[z][0], zcfg[z][1], OP_NEW);
            s_ol = 0;                            /* an empty old file too */
            sweep(zcfg[z][0], zcfg[z][1], OP_REPLACE);
            s_ol = sizeof s_old;
        }
    s_nl = sizeof s_new;
    s_nsfn = 0;
    printf("  %d cut runs; the folder grew a cluster in %d sweeps\n", s_runs, s_grew);
}

/* A name that exists at commit time: fail-if-exists keeps the upload (the caller aborts), the file is untouched. */
static void test_fail_if_exists(void) {
    rd_img_t *b = base(true, 2, true);
    rd_use(b); rd_revive(); mount();
    T_EQ_INT(op(OP_NEW), FS_EEXIST);
    unmount();
    check(OP_ABORT, true, true, "fail-if-exists");
    rd_free(b);
}

/* review-2 I7: the stick's folder reached by its 8.3 alias. store_fs's vol_path_ok asks fsio_real_name for any segment
 * with '~' and refuses a leading-dot long name; this checks that FatFs really resolves the alias to ".hooploop", so
 * the check has something to see, and that the commit's own names are reserved. */
static void test_alias_of_stick_folder(void) {
    rd_img_t *b = base(true, 0, false);
    rd_use(b); rd_revive(); mount();
    FRESULT r = f_mkdir("0:/.hooploop");
    T_CHECK(r == FR_OK || r == FR_EXIST);
    char real[64] = "";
    /* FatFs drops the leading dot and makes "~1.HOO" (not "HOOPLO~1" as review-2 guessed): it has a '~' all the
     * same, which is what vol_path_ok looks for. */
    FILINFO fi;
    T_CHECK(f_stat("0:/.hooploop", &fi) == FR_OK);
    T_EQ_STR(fi.altname, "~1.HOO");
    T_CHECK(strchr(fi.altname, '~') != NULL);
    T_EQ_INT(fsio_real_name(fi.altname, real, sizeof real), FS_OK);
    T_EQ_STR(real, ".hooploop");
    T_EQ_INT(fsio_real_name("~1.hoo", real, sizeof real), FS_OK);   /* any case */
    T_EQ_STR(real, ".hooploop");
    T_EQ_INT(fsio_real_name(DIRP, real, sizeof real), FS_OK);
    T_EQ_STR(real, "Embf");
    T_CHECK(fc_reserved_name("~HL0001A.NEW")); T_CHECK(fc_reserved_name("~hl0001a.new. "));
    T_CHECK(fc_reserved_name("~HL0001A~장미 Rose.JEF")); T_CHECK(fc_reserved_name("~hl0001a~x"));
    T_CHECK(!fc_reserved_name("ROSE.JEF")); T_CHECK(!fc_reserved_name("~ROSE.JEF"));
    T_CHECK(!fc_reserved_name("~HL0001A~")); T_CHECK(!fc_reserved_name("~HLX001A~rose.jef"));
    unmount();
    rd_free(b);
}

/* Recovery by name, in a folder below the root: a parked old file whose name is free goes back to it, one whose name
 * holds the new file goes, a temp goes, a user's file that merely looks similar stays. Sends deeper than recovery
 * looks are refused. */
static void test_recover_by_name(void) {
    rd_img_t *b = base(true, 0, false);
    rd_use(b); rd_revive(); mount();
    T_CHECK(f_mkdir("0:/A") == FR_OK && f_mkdir("0:/A/B") == FR_OK && f_mkdir("0:/A/B/C") == FR_OK);
    put("A/B/C/~HL0000A~장미 Rose.jef", s_old, 700);       /* a replace cut before the new file took the name */
    put("A/B/C/~HL0000B~Keep.jef", s_old, 600);           /* cut after: the new file has the name */
    put("A/B/C/Keep.jef", s_new, 500);
    put("A/B/C/~HL0000C.NEW", s_new, 400);                /* a send's temp */
    put("A/B/~HLROSE~1.JEF", s_new, 300);                 /* not a work name */
    T_EQ_INT(fc_recover(), FS_OK);
    T_EQ_INT(is("A/B/C/장미 Rose.jef", s_old, 700), 1);
    T_EQ_INT(is("A/B/C/Keep.jef", s_new, 500), 1);
    T_EQ_INT(count_prefix("A/B/C", "~HL"), 0);
    T_EQ_INT(is("A/B/~HLROSE~1.JEF", s_new, 300), 1);
    T_CHECK(f_mkdir("0:/A/B/C/4") == FR_OK && f_mkdir("0:/A/B/C/4/5") == FR_OK && f_mkdir("0:/A/B/C/4/5/6") == FR_OK &&
            f_mkdir("0:/A/B/C/4/5/6/7") == FR_OK && f_mkdir("0:/A/B/C/4/5/6/7/8") == FR_OK &&
            f_mkdir("0:/A/B/C/4/5/6/7/8/9") == FR_OK);
    fc_up_t *u;
    T_EQ_INT(fc_begin("A/B/C/4/5/6/7/8", "x.jef", &u), FS_OK);   /* FC_MAX_DEPTH */
    fc_abort(u);
    T_EQ_INT(fc_begin("A/B/C/4/5/6/7/8/9", "x.jef", &u), FS_EINVAL);
    unmount();
    fatcheck_t fc; fatcheck(rdcb, b, 0, &fc);
    T_EQ_INT(fc.errors, 0);
    rd_free(b);
}

int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    fsio_set_root("0:");
    fc_init(".hooploop");
    T_RUN(test_alias_of_stick_folder);
    T_RUN(test_fail_if_exists);
    T_RUN(test_recover_by_name);
    T_RUN(test_sweeps);
    T_DONE();
}
