/* Review-4 proofs, kept as regression tests: each failed at fa8ecab. Same FatFs, metadata journal and power-cut RAM
 * disk as test_fcommit / test_dirops. */
#include <stdlib.h>
#include "fatcheck.h"
#include "fcommit.h"
#include "ff.h"
#include "fsio.h"
#include "fsops.h"
#include "mjournal.h"
#include "ramdisk.h"
#include "t.h"

static FATFS s_fs;
static int mount(void) { memset(&s_fs, 0, sizeof s_fs); return f_mount(&s_fs, "0:", 1) == FR_OK; }
static void unmount(void) { f_mount(NULL, "0:", 0); }
static void rdcb(void *ctx, uint64_t lba, uint8_t out[512]) { rd_read((const rd_img_t *)ctx, lba, out); }
static void put1(const char *a) { FIL f; UINT w; f_open(&f, a, FA_CREATE_NEW | FA_WRITE); f_write(&f, "x", 1, &w); f_close(&f); }

/* ---- M2: the mount made the stick's folder with a plain mkdir, outside the folder-growth guard ----
 * FAT32, 8-sector clusters (128 slots), the root holding exactly 128 one-slot entries (it ends on a cluster
 * boundary), no .hooploop, free clusters holding old directory bytes as on a used card. What the mount does
 * (refresh_prepare_sd: fs_recover, then fs_probe_writable, which makes the folder through the guard, then the machine
 * folders through fc_mkdir) is cut at every sector write; the volume must check clean every time. */
static rd_img_t *full_root(int nshort) {
    rd_img_t *b0 = rd_new(4325376);
    rd_use(b0); rd_revive();
    MKFS_PARM opt = { .fmt = (BYTE)(FM_FAT32 | FM_SFD), .n_fat = 2, .au_size = 4096 };
    static uint8_t work[4096];
    T_CHECK(f_mkfs("0:", &opt, work, sizeof work) == FR_OK);
    T_CHECK(mount());
    for (int i = 0; i < nshort; i++) { char p[40]; snprintf(p, sizeof p, "0:/D%05d.JEF", i); put1(p); }
    uint8_t g[512];
    for (int k = 0; k < 16; k++) { uint8_t *e = g + 32 * k; memset(e, 0, 32); memcpy(e, "GARBAGE JEF", 11); e[11] = 0x20; e[26] = 3; e[29] = 2; }
    for (DWORD c = s_fs.last_clst + 1; c < s_fs.last_clst + 50; c++)
        for (UINT k = 0; k < s_fs.csize; k++) rd_write(b0, s_fs.database + (LBA_t)s_fs.csize * (c - 2) + k, g);
    unmount();
    return b0;
}
static void mount_sequence(void) {
    fc_init(".hooploop");
    (void)fc_recover();
    (void)fc_probe_writable();
    (void)fc_mkdir("", "EMB");
    (void)fc_mkdir("EMB", "Embf");
}
static void m2_mount_folders_guarded_n(int nshort) {
    rd_img_t *b0 = full_root(nshort);
    rd_img_t *c = rd_clone(b0); rd_use(c); rd_revive(); T_CHECK(mount()); rd_reset_count();
    mount_sequence();
    unmount();
    long total = rd_writes(); rd_free(c);
    int bad = 0;
    for (long k = 0; k <= total; k++) {
        rd_img_t *m = rd_clone(b0); rd_use(m); rd_revive(); (void)mount(); rd_reset_count();
        rd_cut_after(k);
        mount_sequence();
        unmount(); rd_revive(); rd_use(m);
        T_CHECK(mount());                                        /* next boot: replay, then the mount again */
        mount_sequence();
        unmount();
        fatcheck_t r; fatcheck(rdcb, m, 0, &r);
        if (r.errors) { bad++; if (bad <= 3) printf("  root %d: cut at %ld: %s\n", nshort, k, r.first_error); }
        rd_free(m);
    }
    printf("  root with %d entries: %ld writes, %d bad cut points\n", nshort, total, bad);
    T_EQ_INT(bad, 0);
    rd_free(b0);
}
static void m2_mount_folders_guarded(void) {
    for (int n = 126; n <= 129; n++) m2_mount_folders_guarded_n(n);
}
/* The hazard is real: the plain f_mkdir the mount used to run damages that card at some cut point. */
static void m2_plain_mkdir_is_unsafe(void) {
    rd_img_t *b0 = full_root(128);
    long total = 0;
    { rd_img_t *c = rd_clone(b0); rd_use(c); rd_revive(); T_CHECK(mount()); rd_reset_count();
      f_mkdir("0:/.hooploop"); unmount(); total = rd_writes(); rd_free(c); }
    int bad = 0;
    for (long k = 0; k <= total; k++) {
        rd_img_t *m = rd_clone(b0); rd_use(m); rd_revive(); (void)mount(); rd_reset_count();
        rd_cut_after(k);
        f_mkdir("0:/.hooploop");
        unmount(); rd_revive(); rd_use(m);
        fatcheck_t r; fatcheck(rdcb, m, 0, &r);
        if (r.errors) bad++;
        rd_free(m);
    }
    printf("  plain f_mkdir: %ld writes, %d bad cut points\n", total, bad);
    T_CHECK(bad > 0);
    rd_free(b0);
}
/* ...and the firmware's mount really is that sequence: no plain mkdir() left in refresh.c. */
static void m2_refresh_has_no_plain_mkdir(void) {
    FILE *f = fopen(SRC_DIR "/main/refresh.c", "r");
    T_CHECK(f != NULL);
    if (!f) return;
    char line[512]; int n = 0, at = 0;
    while (fgets(line, sizeof line, f)) {
        at++;
        const char *p = strstr(line, "mkdir(");
        if (p && (p == line || (p[-1] != '_' && (p[-1] < 'a' || p[-1] > 'z')))) { n++; printf("  refresh.c:%d: %s", at, line); }
    }
    fclose(f);
    T_EQ_INT(n, 0);
}

/* ---- M1: a cut leaves a valid journal header; the card goes into a PC (no journal), which saves, renames or deletes;
 * back in the stick the mount must not write the stale group over the PC's changes ---- */
enum { PC_SAVE, PC_RENAME, PC_DELETE, PC_SAVE_SAME };
static uint8_t s_a[20000], s_pc[30000];
static int putb(const char *a, const uint8_t *p, size_t n) {
    FIL f; UINT w;
    if (f_open(&f, a, FA_CREATE_NEW | FA_WRITE) != FR_OK) return 0;
    if (f_write(&f, p, (UINT)n, &w) != FR_OK || w != n) { f_close(&f); return 0; }
    return f_close(&f) == FR_OK;
}
static int same(const char *a, const uint8_t *p, size_t n) {
    FIL f; UINT r; static uint8_t b[70000];
    if (f_open(&f, a, FA_READ) != FR_OK) return 0;
    FRESULT fr = f_read(&f, b, sizeof b, &r);
    f_close(&f);
    return fr == FR_OK && r == n && !memcmp(b, p, n);
}
static bool gone(const char *a) { FILINFO fi; return f_stat(a, &fi) != FR_OK; }
/* The stick's send: a plain FatFs write (several multi-sector groups), or the firmware's own commit through fcommit,
 * whose hide, rename and unlink are each a group of one or two folder sectors (review-5 MUST-1). */
static void stick_send(bool fc) {
    if (!fc) { (void)putb("0:/EMB/Embf/stick design.jef", s_a, sizeof s_a); return; }
    fc_up_t *u; bool rep;
    fc_init(".hooploop");
    if (fc_begin("EMB/Embf", "stick design.jef", &u)) return;
    if (fc_write(u, s_a, sizeof s_a) || fc_close(u)) { fc_abort(u); return; }
    (void)fc_commit(u, "stick design.jef", false, 1765000000, &rep);
}
static int m1_pc_after_cut(int op, bool fc, int *headers) {
    for (size_t k = 0; k < sizeof s_a; k++) s_a[k] = (uint8_t)(k * 7 + 1);
    for (size_t k = 0; k < sizeof s_pc; k++) s_pc[k] = (uint8_t)(k * 11 + 3);
    rd_img_t *b0 = rd_new(131072);
    rd_use(b0); rd_revive();
    MKFS_PARM opt = { .fmt = (BYTE)(FM_FAT32 | FM_SFD), .n_fat = 2, .au_size = 512 };
    static uint8_t work[4096];
    T_CHECK(f_mkfs("0:", &opt, work, sizeof work) == FR_OK);
    T_CHECK(mount()); f_mkdir("0:/EMB"); f_mkdir("0:/EMB/Embf"); f_mkdir("0:/.hooploop");
    T_CHECK(putb("0:/EMB/Embf/keep.jef", s_a, 5000));
    unmount();
    uint64_t jl = rd_sectors(b0) - MJ_SECTORS;
    rd_img_t *c = rd_clone(b0); rd_use(c); rd_revive(); T_CHECK(mount()); rd_reset_count();
    stick_send(fc);
    unmount();
    long total = rd_writes(); rd_free(c);
    int damaged = 0;
    *headers = 0;
    for (long k = 0; k <= total; k++) {
        rd_img_t *m = rd_clone(b0); rd_use(m); rd_revive(); (void)mount(); rd_reset_count();
        rd_cut_after(k);
        stick_send(fc);
        unmount(); rd_revive();
        uint8_t h[512]; rd_read(m, jl, h);
        if (memcmp(h, "HLMJ", 4)) { rd_free(m); continue; }       /* no header: nothing stale to replay */
        (*headers)++;
        rd_use(m); mj_detach();                                   /* the PC: no journal */
        T_CHECK(mount());
        if (op == PC_RENAME) T_CHECK(f_rename("0:/EMB/Embf/keep.jef", "0:/EMB/Embf/pc renamed.jef") == FR_OK);
        else if (op == PC_DELETE) T_CHECK(f_unlink("0:/EMB/Embf/keep.jef") == FR_OK);
        else T_CHECK(putb(op == PC_SAVE ? "0:/pc saved.jef" : "0:/EMB/Embf/pc saved.jef", s_pc, sizeof s_pc));
        unmount();
        rd_use(m); rd_revive();                                   /* back in the stick */
        int mo = mount(), ok;
        if (mo && fc) { fc_init(".hooploop"); (void)fc_recover(); }
        if (op == PC_RENAME) ok = mo && same("0:/EMB/Embf/pc renamed.jef", s_a, 5000) && gone("0:/EMB/Embf/keep.jef");
        else if (op == PC_DELETE) ok = mo && gone("0:/EMB/Embf/keep.jef");
        else ok = mo && same(op == PC_SAVE ? "0:/pc saved.jef" : "0:/EMB/Embf/pc saved.jef", s_pc, sizeof s_pc) &&
                  same("0:/EMB/Embf/keep.jef", s_a, 5000);
        unmount();
        fatcheck_t r; fatcheck(rdcb, m, 0, &r);
        if (r.errors || !ok) { damaged++; if (damaged <= 2) printf("  cut %ld: pc change kept %d, %s\n", k, ok, r.errors ? r.first_error : "volume clean"); }
        rd_free(m);
    }
    rd_free(b0);
    return damaged;
}
static void m1_replay_after_pc(void) {
    static const char *const PN[] = { "saves a new file in the root", "renames a file in the same folder",
                                      "deletes a file in the same folder", "saves a new file in the same folder" };
    for (int fc = 0; fc < 2; fc++)
        for (int op = 0; op < 4; op++) {
            if (!fc && op == PC_SAVE_SAME) continue;
            int h, d = m1_pc_after_cut(op, fc, &h);
            printf("  %s send, PC %s: %d cut points left a header, %d damaged\n", fc ? "fcommit" : "plain", PN[op], h, d);
            T_CHECK(h > 0);
            T_EQ_INT(d, 0);    /* review-5 MUST-1: a one-sector group's home changed elsewhere is no longer replayed */
        }
}

int main(void) {
    T_RUN(m2_refresh_has_no_plain_mkdir);
    T_RUN(m2_mount_folders_guarded);
    T_RUN(m2_plain_mkdir_is_unsafe);
    T_RUN(m1_replay_after_pc);
    T_DONE();
}
