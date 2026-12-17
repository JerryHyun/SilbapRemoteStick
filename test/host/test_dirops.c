/* Directory changes (fcommit.h fc_relink / fc_mkdir / fc_remove) and name-based recovery on the real FatFs over the
 * power-cut RAM disk under the metadata journal, the same way test_fcommit.c treats the send (review-3 M2, M3, I4):
 *  - every case is cut at EVERY sector write, then the next boot recovers (fc_recover), and that recovery is cut at
 *    every one of its writes and recovered again (a second cut: recovery must be idempotent);
 *  - after each run the volume must pass fatcheck (no cross-link, every chain right), no folder may show the stale
 *    "GARBAGE" entries the free clusters are pre-filled with, no work file (~HL...) may be left, the object
 *    must be under exactly one of its names with its content, and every other file must be untouched;
 *  - transient write errors (the k-th write fails, the card lives on) at every write of a replace and a move, with the
 *    machine saving into the same folder afterwards: the folder is cleaned before the host gets the card (fc_settle),
 *    and the machine's later files are never touched;
 *  - the same sweeps with a TORN sector at the cut (half new / all 0xFF / all 0x00): the journal makes each whole. */
#include <stdlib.h>
#include "fatcheck.h"
#include "fcommit.h"
#include "ff.h"
#include "fsio.h"
#include "fsops.h"
#include "ramdisk.h"
#include "t.h"

static FATFS s_fs;
static uint8_t s_x[1500], s_y[700];
static void rdcb(void *ctx, uint64_t lba, uint8_t out[512]) { rd_read((const rd_img_t *)ctx, lba, out); }
static void mount(void) { memset(&s_fs, 0, sizeof s_fs); T_CHECK(f_mount(&s_fs, "0:", 1) == FR_OK); }
static void unmount(void) { f_mount(NULL, "0:", 0); }
static void put(const char *path, const uint8_t *p, size_t n) {
    FIL f; UINT w; char a[300]; snprintf(a, sizeof a, "0:/%s", path);
    T_CHECK(f_open(&f, a, FA_CREATE_ALWAYS | FA_WRITE) == FR_OK);
    if (n) T_CHECK(f_write(&f, p, (UINT)n, &w) == FR_OK && w == n);
    T_CHECK(f_close(&f) == FR_OK);
}
/* 1 = equals p, 0 = absent, -1 = present with other bytes. */
static int is(const char *path, const uint8_t *p, size_t n) {
    FIL f; UINT r; char a[300]; snprintf(a, sizeof a, "0:/%s", path);
    if (f_open(&f, a, FA_READ) != FR_OK) return 0;
    uint8_t *b = malloc(n + 16);
    FRESULT fr = f_read(&f, b, (UINT)n + 16, &r);
    f_close(&f);
    int ok = fr == FR_OK && r == n && !memcmp(b, p, n);
    free(b);
    return ok ? 1 : -1;
}
static bool isdir(const char *path) { FILINFO fi; char a[300]; snprintf(a, sizeof a, "0:/%s", path); return f_stat(a, &fi) == FR_OK && (fi.fattrib & AM_DIR); }
/* Diagnostics for a failed check: every entry of a folder with its short name, size and first cluster. */
static void dump(const char *dir) {
    FF_DIR d; FILINFO fi; char a[300]; snprintf(a, sizeof a, "0:/%s", dir);
    if (f_opendir(&d, a) != FR_OK) { printf("    /%s: cannot open\n", dir); return; }
    while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) printf("    /%s: '%s' (%s) %lu B\n", dir, fi.fname, fi.altname, (unsigned long)fi.fsize);
    f_closedir(&d);
}
static int count(const char *dir, const char *pre) {
    FF_DIR d; FILINFO fi; int n = 0; char a[300]; snprintf(a, sizeof a, "0:/%s", dir);
    if (f_opendir(&d, a) != FR_OK) return 0;
    while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) if (!pre || !strncasecmp(fi.fname, pre, strlen(pre))) n++;
    f_closedir(&d);
    return n;
}
/* entries of dir whose name equals `name` ignoring case */
static int count_name(const char *dir, const char *name) {
    FF_DIR d; FILINFO fi; int n = 0; char a[300]; snprintf(a, sizeof a, "0:/%s", dir);
    if (f_opendir(&d, a) != FR_OK) return 0;
    while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) if (!strcasecmp(fi.fname, name)) n++;
    f_closedir(&d);
    return n;
}
static bool real_is(const char *dir, const char *name) {
    FF_DIR d; FILINFO fi; bool hit = false; char a[300]; snprintf(a, sizeof a, "0:/%s", dir);
    if (f_opendir(&d, a) != FR_OK) return false;
    while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) if (!strcmp(fi.fname, name)) hit = true;
    f_closedir(&d);
    return hit;
}
/* the ".." of folder `dir` points at the cluster of `parent` (0 for the root) */
static bool dotdot_ok(const char *dir, const char *parent) {
    FF_DIR d; char a[300];
    snprintf(a, sizeof a, "0:/%s", dir);
    if (f_opendir(&d, a) != FR_OK) return false;
    DWORD c = d.obj.sclust; f_closedir(&d);
    snprintf(a, sizeof a, "0:/%s", parent);
    if (f_opendir(&d, a) != FR_OK) return false;
    DWORD pc = d.obj.sclust; f_closedir(&d);
    uint8_t b[512];
    rd_read(rd_current(), s_fs.database + (LBA_t)s_fs.csize * (c - 2), b);
    DWORD got = (DWORD)b[32 + 26] | (DWORD)b[32 + 27] << 8 | ((DWORD)b[32 + 20] | (DWORD)b[32 + 21] << 8) << 16;
    return b[32] == '.' && b[33] == '.' && got == pc;
}

static bool s_f32;
/* A used card: the free data area holds old directory entries ("GARBAGE.JEF" on cluster 3), so a folder that grows
 * over an unzeroed cluster shows them. FAT32 with 512-byte clusters (16 slots) or FAT16 with 2 KiB clusters. Folders:
 * A (a long-named design, an 8.3 one, a subfolder SUB with a file, an empty folder), B (filled to exactly one full
 * cluster: no free slot, no end mark), C (empty), .hooploop. */
static const char *LONG = "장미 Rose design long name.JEF";
static rd_img_t *fresh(void) {
    rd_img_t *img = rd_new(s_f32 ? 131072 : 65536);
    rd_use(img); rd_revive();
    uint8_t g[512];
    for (int k = 0; k < 16; k++) { uint8_t *e = g + 32 * k; memset(e, 0, 32); memcpy(e, "GARBAGE JEF", 11); e[11] = 0x20; e[26] = 3; e[29] = 2; }
    for (uint64_t l = 150; l < 750; l++) rd_write(img, l, g);
    for (uint64_t l = 2050; l < 4000; l++) rd_write(img, l, g);
    MKFS_PARM opt = { .fmt = (BYTE)((s_f32 ? FM_FAT32 : FM_FAT) | FM_SFD), .n_fat = 2, .au_size = s_f32 ? 512 : 2048 };
    static uint8_t work[4096];
    T_CHECK(f_mkfs("0:", &opt, work, sizeof work) == FR_OK);
    mount();
    T_CHECK(f_mkdir("0:/A") == FR_OK && f_mkdir("0:/B") == FR_OK && f_mkdir("0:/C") == FR_OK && f_mkdir("0:/.hooploop") == FR_OK);
    T_CHECK(f_mkdir("0:/A/SUB") == FR_OK && f_mkdir("0:/A/EMPTY") == FR_OK);
    put("A/SUB/INSIDE.JEF", s_y, sizeof s_y);
    put("A/장미 Rose design long name.JEF", s_x, sizeof s_x);
    put("A/rose.jef", s_y, sizeof s_y);
    int slots = s_f32 ? 16 : 64;
    for (int i = 0; i < slots - 2; i++) { char p[64]; snprintf(p, sizeof p, "B/SHORT%02d.JEF", i); put(p, s_y, 10 + i); }
    unmount();
    return img;
}
static int s_nb;   /* SHORT files in B */
static bool others_ok(void) {
    bool ok = is("A/SUB/INSIDE.JEF", s_y, sizeof s_y) == 1 || is("B/SUB/INSIDE.JEF", s_y, sizeof s_y) == 1 || is("SUB/INSIDE.JEF", s_y, sizeof s_y) == 1;
    for (int i = 0; i < s_nb; i++) { char p[64]; snprintf(p, sizeof p, "B/SHORT%02d.JEF", i); ok = ok && is(p, s_y, 10 + i) == 1; }
    return ok;
}

/* ---- the cases: op() does the change; ok(done) says whether the card after recovery is acceptable ---- */
typedef struct { const char *name; int (*op)(void); bool (*ok)(bool done); bool fat16; } case_t;

static int op_rename(void) { return fc_relink("A", LONG, "A", "Renamed design with a long name.JEF"); }
static bool ok_rename(bool done) {
    int a = is("A/장미 Rose design long name.JEF", s_x, sizeof s_x), b = is("A/Renamed design with a long name.JEF", s_x, sizeof s_x);
    return done ? (a == 0 && b == 1) : (a + b == 1 && a >= 0 && b >= 0);
}
static int op_move(void) { return fc_relink("A", LONG, "C", LONG); }
static bool ok_move(bool done) {
    int a = is("A/장미 Rose design long name.JEF", s_x, sizeof s_x), b = is("C/장미 Rose design long name.JEF", s_x, sizeof s_x);
    return done ? (a == 0 && b == 1) : (a + b == 1 && a >= 0 && b >= 0);
}
static int op_move_full(void) { return fc_relink("A", LONG, "B", LONG); }
static bool ok_move_full(bool done) {
    int a = is("A/장미 Rose design long name.JEF", s_x, sizeof s_x), b = is("B/장미 Rose design long name.JEF", s_x, sizeof s_x);
    return done ? (a == 0 && b == 1) : (a + b == 1 && a >= 0 && b >= 0);
}
static int op_move_short_full(void) { return fc_relink("A", "rose.jef", "B", "rose.jef"); }
static bool ok_move_short_full(bool done) {
    int a = is("A/rose.jef", s_y, sizeof s_y), b = is("B/rose.jef", s_y, sizeof s_y);
    return done ? (a == 0 && b == 1) : (a + b == 1 && a >= 0 && b >= 0);
}
static int op_move_dir(void) { return fc_relink("A", "SUB", "B", "SUB"); }
static bool ok_move_dir(bool done) {
    bool a = isdir("A/SUB"), b = isdir("B/SUB");
    if (done ? (a || !b) : (a == b)) return false;
    return b ? dotdot_ok("B/SUB", "B") : dotdot_ok("A/SUB", "A");
}
static int op_move_dir_root(void) { return fc_relink("A", "SUB", "", "SUB"); }
static bool ok_move_dir_root(bool done) {
    bool a = isdir("A/SUB"), b = isdir("SUB");
    if (done ? (a || !b) : (a == b)) return false;
    if (b && is("SUB/INSIDE.JEF", s_y, sizeof s_y) != 1) return false;
    return b ? dotdot_ok("SUB", "") : dotdot_ok("A/SUB", "A");
}
static int op_mkdir_full(void) { return fc_mkdir("B", "A new folder with a long name"); }
static bool ok_mkdir_full(bool done) { bool d = isdir("B/A new folder with a long name"); return done ? d : true; }
static int op_mkdir(void) { return fc_mkdir("C", "Embf"); }
static bool ok_mkdir(bool done) { bool d = isdir("C/Embf"); return (done ? d : true) && (!d || count("C/Embf", NULL) == 0); }
static int op_del(void) { return fc_remove("A/장미 Rose design long name.JEF"); }
static bool ok_del(bool done) { int a = is("A/장미 Rose design long name.JEF", s_x, sizeof s_x); return done ? a == 0 : a >= 0; }
static int op_deldir(void) { return fc_remove("A/EMPTY"); }
static bool ok_deldir(bool done) { return done ? !isdir("A/EMPTY") : true; }
static int op_case(void) { return fc_relink("A", "rose.jef", "A", "Rose.jef"); }
static bool ok_case(bool done) {
    if (count_name("A", "rose.jef") != 1 || is("A/rose.jef", s_y, sizeof s_y) != 1) return false;
    return done ? real_is("A", "Rose.jef") : true;
}

static const case_t CASES[] = {
    { "rename in a folder",            op_rename,          ok_rename,          true },
    { "move to another folder",        op_move,            ok_move,            true },
    { "move into a full folder",       op_move_full,       ok_move_full,       true },
    { "move 8.3 name into full folder",op_move_short_full, ok_move_short_full, true },
    { "move a folder (..)",            op_move_dir,        ok_move_dir,        true },
    { "move a folder to the root",     op_move_dir_root,   ok_move_dir_root,   false },
    { "mkdir in a full folder",        op_mkdir_full,      ok_mkdir_full,      true },
    { "mkdir",                         op_mkdir,           ok_mkdir,           true },
    { "delete a file",                 op_del,             ok_del,             true },
    { "delete an empty folder",        op_deldir,          ok_deldir,          true },
    { "case-only rename",              op_case,            ok_case,            true },
};
#define NCASES (int)(sizeof CASES / sizeof CASES[0])

/* The invariant after recovery; returns the number of violations and prints the first. */
static int verify(const case_t *c, bool done, const char *where, bool quiet) {
    int bad = 0;
    fatcheck_t fc;
    fatcheck(rdcb, rd_current(), 0, &fc);
    if (fc.errors || fc.crosslinks) { bad++; if (!quiet) printf("  %s: fatcheck %d error(s): %s\n", where, fc.errors, fc.first_error); }
    mount();
    const char *dirs[] = { "", "A", "B", "C", "A/SUB", "B/SUB", "SUB" };
    for (size_t i = 0; i < sizeof dirs / sizeof dirs[0]; i++) {
        int g = count(dirs[i], "GARBAGE"), r = count(dirs[i], "~HL");
        if (g || r) { bad++; if (!quiet) printf("  %s: /%s has %d stale entries, %d work files\n", where, dirs[i], g, r); }
    }
    FILINFO hf;   /* review-3 minor: machines that list folders must not show the stick's folder */
    if (!strstr(where, "uncut") && (f_stat("0:/.hooploop", &hf) != FR_OK || !(hf.fattrib & AM_HID)))   /* set by the mount's recovery */ { bad++; if (!quiet) printf("  %s: .hooploop not hidden\n", where); }
    if (!c->ok(done)) {
        bad++;
        if (!quiet) { printf("  %s: the object is not under exactly one name (done=%d)\n", where, (int)done); dump("A"); }
    }
    if (!others_ok()) { bad++; if (!quiet) printf("  %s: another file changed\n", where); }
    unmount();
    return bad;
}

static long s_runs;
/* Every cut point of the case (torn: the cut sector torn that way), then every cut point of its recovery. Returns the
 * number of runs that broke the invariant. */
static int sweep(const case_t *c, int tear, bool quiet) {
    int bad = 0;
    rd_img_t *b = fresh();
    rd_img_t *img = rd_clone(b);
    rd_use(img); rd_revive(); mount(); rd_reset_count();
    fc_init(".hooploop");
    int rc0 = c->op();
    long total = rd_writes();
    unmount();
    T_EQ_INT(rc0, FS_OK);
    char where[128];
    snprintf(where, sizeof where, "%s %s uncut", s_f32 ? "FAT32" : "FAT16", c->name);
    bad += verify(c, true, where, quiet) ? 1 : 0;
    rd_free(img);
    for (long k = 0; k <= total; k++) {
        img = rd_clone(b);
        rd_use(img); rd_revive(); mount(); rd_reset_count();
        fc_init(".hooploop");
        rd_tear(tear);
        rd_cut_after(k);
        int rc = c->op();
        bool done = rc == FS_OK && !rd_dead();
        unmount(); rd_revive();
        rd_img_t *after = rd_clone(img);
        mount(); rd_reset_count();
        fc_init(".hooploop");
        int rr = fc_recover();
        long rw = rd_writes();
        unmount();
        snprintf(where, sizeof where, "%s %s cut=%ld/%ld%s", s_f32 ? "FAT32" : "FAT16", c->name, k, total,
                 tear == RD_TEAR_HALF ? " torn-half" : tear == RD_TEAR_FF ? " torn-FF" : tear == RD_TEAR_00 ? " torn-00" : "");
        int v = verify(c, done, where, quiet) + (rr != FS_OK);
        if (rr != FS_OK && !quiet) printf("  %s: recovery %d\n", where, rr);
        bad += v ? 1 : 0;
        s_runs++;
        for (long j = 0; j < rw; j++) {               /* the second cut (torn the same way), inside the recovery */
            rd_img_t *r2 = rd_clone(after);
            rd_use(r2); rd_revive(); mount(); rd_reset_count();
            fc_init(".hooploop");
            rd_tear(tear);
            rd_cut_after(j);
            (void)fc_recover();
            unmount(); rd_revive(); mount();
            fc_init(".hooploop");
            int r3 = fc_recover();
            unmount();
            snprintf(where, sizeof where, "%s %s cut=%ld recut=%ld", s_f32 ? "FAT32" : "FAT16", c->name, k, j);
            bad += (verify(c, done, where, quiet) + (r3 != FS_OK)) ? 1 : 0;
            s_runs++;
            rd_free(r2);
        }
        rd_free(after);
        rd_free(img);
    }
    rd_free(b);
    return bad;
}

static void test_cut_every_sector(void) {
    for (int f = 1; f >= 0; f--) {
        s_f32 = f;
        s_nb = s_f32 ? 14 : 62;
        for (int i = 0; i < NCASES; i++) {
            if (!s_f32 && !CASES[i].fat16) continue;
            long r0 = s_runs;
            int bad = sweep(&CASES[i], RD_TEAR_NONE, false);
            printf("  %s %-32s %5ld runs, %d bad\n", s_f32 ? "FAT32" : "FAT16", CASES[i].name, s_runs - r0, bad);
            T_EQ_INT(bad, 0);
        }
    }
    printf("  %ld cut runs\n", s_runs);
}

/* Torn sectors: the metadata journal turns a torn FAT or directory sector into a whole one. */
static void test_torn_sectors(void) {
    s_f32 = true; s_nb = 14;
    static const int modes[] = { RD_TEAR_HALF, RD_TEAR_FF, RD_TEAR_00 };
    static const char *mn[] = { "half", "0xFF", "0x00" };
    for (int m = 0; m < 3; m++) {
        int tot = 0;
        for (int i = 0; i < NCASES; i++) {
            int bad = sweep(&CASES[i], modes[m], !getenv("DIROPS_TORN_V"));
            if (bad) printf("  torn %-4s %-32s %d bad cut point(s)\n", mn[m], CASES[i].name, bad);
            tot += bad;
        }
        printf("  torn %s: %d bad cut point(s) over all cases\n", mn[m], tot);
        T_EQ_INT(tot, 0);
    }
}

/* ---- transient write errors ---- */
static const char *TGT = "EMB/Embf/장미 Rose design long name.JEF";
static uint8_t s_old[1500], s_new[2600], s_later[900];
static rd_img_t *fresh_send(void) {
    rd_img_t *img = fresh();
    mount();
    T_CHECK(f_mkdir("0:/EMB") == FR_OK && f_mkdir("0:/EMB/Embf") == FR_OK);
    put(TGT, s_old, sizeof s_old);
    unmount();
    return img;
}
static int replace_op(void) {
    fc_up_t *u;
    int rc = fc_begin("EMB/Embf", "장미 Rose design long name.JEF", &u);
    if (rc) return rc;
    rc = fc_write(u, s_new, sizeof s_new);
    if (!rc) rc = fc_close(u);
    if (rc) { fc_abort(u); return rc; }
    return fc_commit(u, "장미 Rose design long name.JEF", true, 1765000000, NULL);
}
/* settle: fc_settle runs before the host gets the card (fsops fs_release); without it, a work file may survive into
 * the machine's time. machine_replaces: the machine then deletes the design and saves its own under the same name. */
static int transient(int (*op)(void), bool settle, bool machine_replaces, bool want_new_or_old) {
    int bad = 0;
    rd_img_t *b = fresh_send();
    rd_img_t *img = rd_clone(b);
    rd_use(img); rd_revive(); mount(); rd_reset_count(); fc_init(".hooploop");
    T_EQ_INT(op(), FS_OK);
    long total = rd_writes();
    unmount(); rd_free(img);
    for (long k = 0; k < total; k++) {
        if (getenv("DIROPS_K") && k != atol(getenv("DIROPS_K"))) continue;
        img = rd_clone(b);
        rd_use(img); rd_revive(); mount(); rd_reset_count(); fc_init(".hooploop");
        (void)fc_recover();                     /* the mount's own recovery (nothing to do) */
        rd_reset_count();
        rd_fail_once(k);
        (void)op();
        if (settle) (void)fc_settle();
        rd_fail_once(-1);                       /* a failure the op did not reach is not the machine's */
        unmount();
        /* the host's turn: the machine saves a design into the same folder (and maybe replaces ours) */
        mount();
        if (machine_replaces) { char a[300]; snprintf(a, sizeof a, "0:/%s", TGT); f_unlink(a); put(TGT, s_later, sizeof s_later); }
        put("EMB/Embf/MACHINE.JEF", s_later, sizeof s_later);
        unmount();
        /* the next mount */
        mount(); fc_init(".hooploop");
        int rr = fc_recover();
        int t_new = is(TGT, s_new, sizeof s_new), t_old = is(TGT, s_old, sizeof s_old), t_m = is(TGT, s_later, sizeof s_later);
        int later = is("EMB/Embf/MACHINE.JEF", s_later, sizeof s_later);
        int work = count("EMB/Embf", "~HL");
        unmount();
        fatcheck_t fc;
        fatcheck(rdcb, img, 0, &fc);
        bool ok = rr == FS_OK && later == 1 && !fc.errors && (machine_replaces ? t_m == 1 : (t_new == 1 || (want_new_or_old && t_old == 1)));
        if (settle) ok = ok && !work;           /* settled: nothing of the stick's is left for the machine to see */
        if (!ok) {
            bad++;
            printf("  fail-once at write %ld/%ld (settle=%d machine=%d): rec=%d target new=%d old=%d machine's=%d later=%d work=%d fatcheck=%d %s\n",
                   k, total, (int)settle, (int)machine_replaces, rr, t_new, t_old, t_m, later, work, fc.errors, fc.first_error);
        }
        rd_free(img);
    }
    rd_free(b);
    return bad;
}
static int move_op(void) { return fc_relink("EMB/Embf", "장미 Rose design long name.JEF", "C", "장미 Rose design long name.JEF"); }
static int move_transient(bool settle) {
    int bad = 0;
    rd_img_t *b = fresh_send();
    rd_img_t *img = rd_clone(b);
    rd_use(img); rd_revive(); mount(); rd_reset_count(); fc_init(".hooploop");
    T_EQ_INT(move_op(), FS_OK);
    long total = rd_writes();
    unmount(); rd_free(img);
    for (long k = 0; k < total; k++) {
        img = rd_clone(b);
        rd_use(img); rd_revive(); mount(); fc_init(".hooploop"); (void)fc_recover(); rd_reset_count();
        rd_fail_once(k);
        (void)move_op();
        if (settle) (void)fc_settle();
        rd_fail_once(-1);
        unmount();
        /* the machine saves a new design under the source name */
        mount(); put(TGT, s_later, sizeof s_later); unmount();
        mount(); fc_init(".hooploop");
        int rr = fc_recover();
        int src = is(TGT, s_later, sizeof s_later), moved = is("C/장미 Rose design long name.JEF", s_old, sizeof s_old);
        unmount();
        fatcheck_t fc;
        fatcheck(rdcb, img, 0, &fc);
        if (!(rr == FS_OK && src == 1 && !fc.errors && (moved == 1 || moved == 0))) {
            bad++;
            printf("  move fail-once at %ld/%ld (settle=%d): rec=%d machine's=%d moved=%d fatcheck=%d %s\n",
                   k, total, (int)settle, rr, src, moved, fc.errors, fc.first_error);
        }
        rd_free(img);
    }
    rd_free(b);
    return bad;
}
/* Self-attack on I5: the folder a send writes into, named by its 8.3 alias (or another case), is the same folder. */
static void test_in_use_alias(void) {
    s_f32 = true; s_nb = 14;
    rd_img_t *b = fresh();
    rd_use(b); rd_revive(); mount();
    T_CHECK(f_mkdir("0:/Embroidery designs") == FR_OK && f_mkdir("0:/Embroidery designs/Roses and leaves") == FR_OK);
    T_CHECK(f_unlink("0:/.hooploop") == FR_OK);  /* a card the stick has never written to */
    fc_init(".hooploop");
    fc_up_t *u;
    T_EQ_INT(fc_begin("Embroidery designs/Roses and leaves", "a.jef", &u), FS_OK);
    T_CHECK(fc_path_in_use("Embroidery designs"));
    T_CHECK(fc_path_in_use("EMBROIDERY DESIGNS/roses and leaves"));
    T_CHECK(fc_path_in_use("EMBROI~1"));                          /* the folder's 8.3 alias */
    T_CHECK(fc_path_in_use("EMBROI~1/ROSESA~1"));
    T_CHECK(!fc_path_in_use("A"));
    T_CHECK(!fc_path_in_use("Embroidery designs/other"));
    T_EQ_INT(fc_remove("EMBROI~1/ROSESA~1"), FS_EINUSE);
    fc_abort(u);
    unmount();
    rd_free(b);
}

/* Self-attack: a folder moved into itself or into one of its own subfolders (also by an alias) would cut it off from
 * the tree as a loop that no FAT driver can reach or free. It must be refused and change nothing. */
static void test_move_into_itself(void) {
    s_f32 = true; s_nb = 14;
    rd_img_t *b = fresh();
    rd_use(b); rd_revive(); mount(); fc_init(".hooploop");
    T_CHECK(f_mkdir("0:/A/SUB/Deeper folder") == FR_OK);
    T_CHECK(f_mkdir("0:/Embroidery designs") == FR_OK && f_mkdir("0:/Embroidery designs/Roses") == FR_OK);
    /* fsops refuses "X into X/..." by name; an alias of the source got past that test */
    T_EQ_INT(fc_relink("", "EMBROI~1", "Embroidery designs/Roses", "EMBROI~1"), FS_EINTO_SELF);
    T_CHECK(isdir("Embroidery designs/Roses"));
    T_CHECK(fc_relink("", "A", "A/SUB", "A") != FS_OK);
    T_CHECK(fc_relink("", "A", "A/SUB/Deeper folder", "A") != FS_OK);
    T_CHECK(fc_relink("", "a", "A/SUB/DEEPER~1", "x") != FS_OK);
    T_CHECK(fc_relink("A", "SUB", "A/SUB", "SUB") != FS_OK);
    T_CHECK(fc_relink("", "A", "A", "A2") != FS_OK);
    unmount();
    fatcheck_t fc;
    fatcheck(rdcb, b, 0, &fc);
    T_EQ_INT(fc.errors, 0);
    mount();
    T_CHECK(isdir("A/SUB/Deeper folder") && is("A/SUB/INSIDE.JEF", s_y, sizeof s_y) == 1);
    unmount();
    rd_free(b);
}

static void test_transient_errors(void) {
    s_f32 = true; s_nb = 14;
    T_EQ_INT(transient(replace_op, true, false, true), 0);    /* settled before the host: old or new, nothing left */
    T_EQ_INT(transient(replace_op, false, false, true), 0);   /* not settled: the next mount still gets it right */
    T_EQ_INT(transient(replace_op, false, true, false), 0);   /* the machine replaced the design: its file stays */
    T_EQ_INT(move_transient(true), 0);
    T_EQ_INT(move_transient(false), 0);
}

/* review-4 S2: a commit that reports failure must not have saved the design (the app and the LCD would say "failed"
 * for a design that is on the card). A write error at every write of a replace. */
static void test_failed_commit_not_saved(void) {
    s_f32 = true; s_nb = 14;
    rd_img_t *b = fresh_send();
    rd_img_t *img = rd_clone(b);
    rd_use(img); rd_revive(); mount(); rd_reset_count(); fc_init(".hooploop");
    T_EQ_INT(replace_op(), FS_OK);
    long total = rd_writes();
    unmount(); rd_free(img);
    int wrong = 0;
    for (long k = 0; k < total; k++) {
        img = rd_clone(b);
        rd_use(img); rd_revive(); mount(); rd_reset_count(); fc_init(".hooploop");
        rd_fail_once(k);
        int rc = replace_op();
        rd_fail_once(-1);
        if (rc && is(TGT, s_new, sizeof s_new) == 1) { wrong++; printf("  fail at %ld/%ld: rc %d, yet saved\n", k, total, rc); }
        unmount();
        rd_free(img);
    }
    rd_free(b);
    T_EQ_INT(wrong, 0);
}

int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    fsio_set_root("0:");
    for (size_t i = 0; i < sizeof s_x; i++) s_x[i] = (uint8_t)(i * 7 + 1);
    for (size_t i = 0; i < sizeof s_y; i++) s_y[i] = (uint8_t)(i * 11 + 3);
    for (size_t i = 0; i < sizeof s_old; i++) s_old[i] = (uint8_t)(i * 5 + 2);
    for (size_t i = 0; i < sizeof s_new; i++) s_new[i] = (uint8_t)(i * 13 + 5);
    for (size_t i = 0; i < sizeof s_later; i++) s_later[i] = (uint8_t)(i * 3 + 9);
    T_RUN(test_cut_every_sector);
    T_RUN(test_transient_errors);
    T_RUN(test_failed_commit_not_saved);
    T_RUN(test_in_use_alias);
    T_RUN(test_move_into_itself);
    T_RUN(test_torn_sectors);
    T_DONE();
}
