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

int main(void) {
    T_RUN(m2_refresh_has_no_plain_mkdir);
    T_RUN(m2_mount_folders_guarded);
    T_RUN(m2_plain_mkdir_is_unsafe);
    T_DONE();
}
