/* A card as CARD_PREPARE leaves it (the default profile on a 128 GB card: FAT32, 4 GiB, 4 KiB clusters, partition at
 * LBA 2048), then what the stick does with it: boot mount, the layout folders, a re-mount exactly as sdcard_remount
 * does it (f_mount NULL, then forced mount), and the first steps of a send (fc_recover, fc_begin, write, commit).
 * Sparse RAM disk, so 250 M sectors cost nothing. Every step must succeed, each time after a re-mount. */
#include <stdlib.h>
#include <string.h>
#include "card_layout.h"
#include "diag.h"
#include "fatcheck.h"
#include "fcommit.h"
#include "ff.h"
#include "fsio.h"
#include "fsops.h"
#include "ramdisk.h"
#include "t.h"

#define S_128GB 250000000ull
static FATFS s_fs;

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
static int remount(void) {                     /* sdcard_remount() */
    f_mount(NULL, "0:", 0);
    FRESULT r = f_mount(&s_fs, "0:", 1);
    if (r != FR_OK) r = f_mount(&s_fs, "0:", 1);
    return (int)r;
}

static void test_prepared_128gb(void) {
    card_plan_t p;
    T_EQ_INT(card_plan(0, S_128GB, &p), 0);
    rd_img_t *img = rd_new(S_128GB);
    rd_use(img); rd_revive();
    format_img(img, &p);
    memset(&s_fs, 0, sizeof s_fs);
    T_EQ_INT(f_mount(&s_fs, "0:", 1), FR_OK);                 /* the boot mount */
    fsio_set_root("0:");
    T_EQ_INT(fc_recover(), FS_OK);                            /* refresh_prepare_sd */
    T_EQ_INT(fsio_mkdir("EMB"), FS_OK);
    T_EQ_INT(fsio_mkdir("EMB/Embf"), FS_OK);
    DWORD fc = 0; FATFS *fp = NULL;
    T_EQ_INT(f_getfree("0:", &fc, &fp), FR_OK);
    T_CHECK(fc > 1000000);
    for (int round = 0; round < 3; round++) {                 /* the re-mount of each send */
        T_EQ_INT(remount(), FR_OK);
        T_EQ_INT(f_getfree("0:", &fc, &fp), FR_OK);
        T_EQ_INT(fc_recover(), FS_OK);
        fc_up_t *u = NULL;
        T_EQ_INT(fc_begin("EMB/Embf", "Rose design (99).JEF", &u), FS_OK);
        uint8_t data[1500]; memset(data, 0x5A, sizeof data);
        T_EQ_INT(fc_write(u, data, sizeof data), FS_OK);
        T_EQ_INT(fc_close(u), FS_OK);
        char name[64] = "Rose.JEF";
        T_EQ_INT(fc_commit(u, name, true, 1765000000, NULL), FS_OK);
    }
    f_mount(NULL, "0:", 0);
    rd_free(img);
}

static void test_diag_ring(void) {
    char out[48];
    memset(&g_diag, 0, sizeof g_diag);
    diag_format(out, sizeof out);
    T_CHECK(out[0] == 0);                                     /* nothing failed: empty */
    diag_note('M', 7); diag_note('M', 7); diag_note('I', 1);
    diag_format(out, sizeof out);
    T_CHECK(!strcmp(out, "d:M7 I1"));                         /* a repeat adds nothing */
    for (int i = 0; i < 10; i++) diag_note('F', i);
    diag_format(out, sizeof out);
    T_CHECK(!strcmp(out, "d:F4 F5 F6 F7 F8 F9"));             /* the last six, oldest first */
    T_CHECK(strlen(out) < sizeof out);
    /* the heap is always last, with or without a failure letter, and alone when nothing failed */
    memset(&g_diag, 0, sizeof g_diag);
    g_diag.free_kb = 61; g_diag.big_kb = 31; g_diag.min_kb = 44;
    diag_format(out, sizeof out);
    T_CHECK(!strcmp(out, "d:h61/31/44"));
    diag_note('V', 530); diag_note('B', 2);
    diag_format(out, sizeof out);
    T_CHECK(!strcmp(out, "d:V530 B2 h61/31/44"));
    for (int i = 0; i < 10; i++) diag_note('F', 10000 + i);
    diag_format(out, sizeof out);
    T_CHECK(strlen(out) < 48 && strstr(out, " h61/31/44"));  /* long failure lists give way to the heap, not the other way */
    memset(&g_diag, 0, sizeof g_diag);
}

int main(void) {
    setenv("RD_NOJOURNAL", "1", 1);
    setvbuf(stdout, NULL, _IOLBF, 0);
    fc_init(".hooploop");
    T_RUN(test_diag_ring);
    T_RUN(test_prepared_128gb);
    T_DONE();
}
