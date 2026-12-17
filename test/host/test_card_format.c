/* The card formatter (main/card_layout.c) checked without external tools (review-2: card_layout_fsck is skipped in
 * the VM, which has no dosfstools or mtools). For each profile at the sizes where the layout changes, the write list
 * card_prepare would send is applied to a sparse RAM card (MBR included), then:
 *   - the in-repo FAT checker (fatcheck.c, no FatFs code) reads the volume at the partition's LBA: boot sector, FAT
 *     type by cluster count, FSINFO, both FAT copies, root folder; no error;
 *   - ESP-IDF's FatFs (the stick's own reader) mounts the card through the MBR as the stick does, makes EMB/Embf,
 *     writes a 70000-byte file, reads it back byte-equal, and the checker passes again with the file's chain checked.
 * The Python fsck test (test_card_layout_fsck.py) stays as a second, independent check where dosfstools exist. */
#include <stdlib.h>
#include <string.h>
#include "card_layout.h"
#include "fatcheck.h"
#include "ff.h"
#include "ramdisk.h"
#include "t.h"

#define MIB (1024u * 1024u / 512u)
static void rdcb(void *ctx, uint64_t lba, uint8_t out[512]) { rd_read((const rd_img_t *)ctx, lba, out); }

static void format(rd_img_t *img, const card_plan_t *p) {
    card_write_t w[CARD_WRITES_MAX];
    int n = card_write_list(p, w, CARD_WRITES_MAX);
    T_CHECK(n > 0);
    static uint8_t sec[512], zero[512];
    for (int i = 0; i < n; i++) {
        if (w[i].kind == CARD_W_ZERO) {
            for (uint32_t k = 0; k < w[i].count; k++) rd_write(img, (uint64_t)w[i].lba + k, zero);
            continue;
        }
        memset(sec, 0, sizeof sec);
        switch (w[i].kind) {
        case CARD_W_MBR: card_mbr(p, 0x5EED1234, sec); break;
        case CARD_W_VBR: case CARD_W_VBR_BACKUP: card_vbr(p, 0x1234ABCD, "HOOPLOOP   ", sec); break;
        case CARD_W_FSINFO: case CARD_W_FSINFO_BACKUP: card_fsinfo(p, sec); break;
        case CARD_W_FAT_FIRST: card_fat_first_sector(p, sec); break;
        case CARD_W_ROOT_FIRST: card_root_first_sector(p, "HOOPLOOP   ", sec); break;
        default: T_CHECK(0); break;
        }
        rd_write(img, w[i].lba, sec);
    }
}

static void one(int prof, uint64_t sectors) {
    card_plan_t p;
    T_EQ_INT(card_plan(prof, sectors, &p), 0);
    rd_img_t *img = rd_new(sectors);
    rd_use(img); rd_revive();
    format(img, &p);
    fatcheck_t fc;
    fatcheck(rdcb, img, p.part_lba, &fc);
    if (fc.errors) printf("  prof %d, %llu sectors: %s\n", prof, (unsigned long long)sectors, fc.first_error);
    T_EQ_INT(fc.errors, 0); T_EQ_INT(fc.fat_copy_diff, 0); T_EQ_INT(fc.fat_bits, p.fat_bits); T_EQ_INT((int)fc.lost, 0);

    static FATFS fs;
    memset(&fs, 0, sizeof fs);
    T_EQ_INT(f_mount(&fs, "0:", 1), FR_OK);
    T_EQ_INT(fs.fs_type == FS_FAT32 ? 32 : fs.fs_type == FS_FAT16 ? 16 : 12, p.fat_bits);
    T_EQ_INT(f_mkdir("0:/EMB"), FR_OK); T_EQ_INT(f_mkdir("0:/EMB/Embf"), FR_OK);
    static uint8_t data[70000], back[70000];
    for (size_t i = 0; i < sizeof data; i++) data[i] = (uint8_t)(i * 2654435761u >> 13);
    FIL f; UINT n;
    T_EQ_INT(f_open(&f, "0:/EMB/Embf/ROSE.JEF", FA_CREATE_NEW | FA_WRITE), FR_OK);
    T_EQ_INT(f_write(&f, data, sizeof data, &n), FR_OK); T_EQ_INT(n, sizeof data);
    T_EQ_INT(f_close(&f), FR_OK);
    T_EQ_INT(f_open(&f, "0:/EMB/Embf/ROSE.JEF", FA_READ), FR_OK);
    T_EQ_INT(f_read(&f, back, sizeof back, &n), FR_OK); T_EQ_INT(n, sizeof back);
    f_close(&f);
    T_CHECK(!memcmp(data, back, sizeof data));
    f_mount(NULL, "0:", 0);
    fatcheck(rdcb, img, p.part_lba, &fc);
    if (fc.errors) printf("  prof %d, %llu sectors, after a write: %s\n", prof, (unsigned long long)sectors, fc.first_error);
    T_EQ_INT(fc.errors, 0); T_EQ_INT(fc.fat_copy_diff, 0); T_EQ_INT((int)fc.files, 1); T_EQ_INT((int)fc.dirs, 2);
    T_EQ_INT((int)fc.lost, 0);
    rd_free(img);
}

static void test_profiles(void) {
    static const struct { int prof; uint64_t sectors; } C[] = {
        { 0, 64ull * MIB }, { 0, 2000ull * 1000 * 1000 / 512 }, { 0, 4096ull * MIB + MIB },
        { 0, 32ull * 1000 * 1000 * 1000 / 512 },
        { 1, 64ull * MIB }, { 1, 1945ull * MIB - 1 }, { 1, 1945ull * MIB }, { 1, 1945ull * MIB + 1 },
        { 1, 32ull * 1000 * 1000 * 1000 / 512 },
    };
    for (size_t i = 0; i < sizeof C / sizeof C[0]; i++) one(C[i].prof, C[i].sectors);
}

/* Review-5 MUST-2: a FAT card the stick cannot mount (FatFs's own layout at LBA 63, a superfloppy) or an exFAT card is
 * looked at before it is formatted: any root entry but the label refuses the preparation; blank, label-only and
 * emptied cards, and the stick's own empty layout, are still prepared. */
static int rdsec(void *ctx, uint32_t lba, uint8_t out[512]) { rd_read((const rd_img_t *)ctx, lba, out); return 0; }
static int root_has_files(rd_img_t *img) { static uint8_t b[512]; rd_read(img, 0, b); return card_root_has_files(rdsec, img, b) == 1; }
static void foreign(const char *what, BYTE fmt, uint64_t sectors, int files, int want) {
    rd_img_t *img = rd_new(sectors);
    rd_use(img); rd_revive();
    MKFS_PARM opt = { .fmt = fmt, .n_fat = 2 };
    static uint8_t work[4096];
    T_EQ_INT(f_mkfs("0:", &opt, work, sizeof work), FR_OK);
    static FATFS fs;
    memset(&fs, 0, sizeof fs);
    T_EQ_INT(f_mount(&fs, "0:", 1), FR_OK);
    f_setlabel("0:MYCARD");
    FIL f; UINT n;
    if (files == 1) { f_mkdir("0:/EMB"); f_open(&f, "0:/EMB/rose.jef", FA_CREATE_NEW | FA_WRITE); f_write(&f, "design", 6, &n); f_close(&f); }
    if (files == 2) { f_open(&f, "0:/x.jef", FA_CREATE_NEW | FA_WRITE); f_close(&f); f_unlink("0:/x.jef"); }   /* emptied */
    if (files == 3) { f_mkdir("0:/System Volume Information"); f_chmod("0:/System Volume Information", AM_HID | AM_SYS, AM_HID | AM_SYS); }
    if (files == 4) { f_mkdir("0:/HIDDEN"); f_chmod("0:/HIDDEN", AM_HID, AM_HID); }   /* hidden alone is still a folder of the owner's */
    f_mount(NULL, "0:", 0);
    int got = root_has_files(img);
    if (got != want) printf("  %s: %d, want %d\n", what, got, want);
    T_EQ_INT(got, want);
    rd_free(img);
}
static void test_foreign_card_with_files_refused(void) {
    foreign("FAT16 at LBA 63, 2 GB, a design", FM_FAT, 3906250, 1, 1);
    foreign("FAT16 at LBA 63, 2 GB, label only", FM_FAT, 3906250, 0, 0);
    foreign("FAT16 at LBA 63, 2 GB, emptied", FM_FAT, 3906250, 2, 0);
    /* review-6 S1: Windows adds a hidden+system System Volume Information to a card it has seen: not the owner's files */
    foreign("FAT16, only System Volume Information", FM_FAT, 3906250, 3, 0);
    foreign("FAT32, only System Volume Information", FM_FAT32, 7812500, 3, 0);
    foreign("FAT32, a hidden-only folder", FM_FAT32, 7812500, 4, 1);
    foreign("FAT32 at LBA 63, 4 GB, a design", FM_FAT32, 7812500, 1, 1);
    foreign("FAT32 at LBA 63, 4 GB, label only", FM_FAT32, 7812500, 0, 0);
    foreign("superfloppy FAT32, a design", FM_FAT32 | FM_SFD, 7812500, 1, 1);
    foreign("superfloppy FAT32, empty", FM_FAT32 | FM_SFD, 7812500, 0, 0);
    /* exFAT (hand-made: this FatFs has no exFAT): boot sector at 8192, heap at +2048, root cluster 5, 32 KiB clusters */
    for (int withfile = 0; withfile < 3; withfile++) {
        rd_img_t *img = rd_new(7812500);
        static uint8_t b[512];
        memset(b, 0, 512); b[446 + 4] = 0x07; b[446 + 9] = 0x20; b[510] = 0x55; b[511] = 0xAA;   /* MBR entry 0 at 8192 */
        rd_write(img, 0, b);
        memset(b, 0, 512); memcpy(b + 3, "EXFAT   ", 8); b[89] = 0x08; b[96] = 5; b[108] = 9; b[109] = 6; b[510] = 0x55; b[511] = 0xAA;
        rd_write(img, 8192, b);
        memset(b, 0, 512); b[0] = 0x83; b[32] = 0x81; b[64] = 0x82;
        if (withfile) { b[96] = 0x85; b[128] = 0xC0; b[160] = 0xC1; }
        if (withfile == 2) b[96 + 4] = 0x06;                          /* hidden + system: System Volume Information */
        rd_write(img, 8192 + 2048 + (3u << 6), b);
        T_EQ_INT(root_has_files(img), withfile == 1);
        rd_free(img);
    }
    /* a blank card, and the stick's own empty layout */
    rd_img_t *img = rd_new(64ull * MIB);
    T_EQ_INT(root_has_files(img), 0);
    card_plan_t p;
    T_EQ_INT(card_plan(0, 64ull * MIB, &p), 0);
    rd_use(img); rd_revive();
    format(img, &p);
    T_EQ_INT(root_has_files(img), 0);
    rd_free(img);
}

int main(void) {
    T_RUN(test_profiles);
    T_RUN(test_foreign_card_with_files_refused);
    T_DONE();
}
