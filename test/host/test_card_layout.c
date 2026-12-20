#include "t.h"
#include "card_layout.h"
#include <stdlib.h>
#include <string.h>

/* Card sizes in 512-byte sectors, as real cards report them. 2 GB is deliberately not a multiple of 8. */
#define S_64MIB  131072ull
#define S_2GB    3906250ull       /* 2,000,000,000 bytes */
#define S_8GB    15523840ull      /* a typical "8 GB" SDHC */
#define S_32GB   62333952ull      /* a typical "32 GB" SDHC */
static const uint64_t sizes[] = { S_64MIB, S_2GB, S_8GB, S_32GB };

static uint16_t r16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t r32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void w32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static void test_plan_limits(void) {
    for (int prof = 0; prof < 2; prof++) {
        for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
            card_plan_t p;
            T_EQ_INT(card_plan(prof, sizes[i], &p), 0);
            uint64_t bound = prof ? CARD_P1_MAX_SECTORS : CARD_P0_MAX_SECTORS;
            uint64_t avail = (sizes[i] - 2048) / 8 * 8;
            T_EQ_INT(p.part_lba, 2048);
            T_EQ_INT(p.part_sectors, avail < bound ? avail : bound);
            T_EQ_INT(p.fat_count, 2);
            T_EQ_INT(p.fat_bits, prof ? 16 : 32);
            T_EQ_INT(p.mbr_type, prof ? 0x0E : 0x0C);
            T_EQ_INT(p.root_entries, prof ? 512 : 0);
            if (prof) T_CHECK(p.clusters >= 4085 && p.clusters <= 65524);
            else T_CHECK(p.clusters >= 65525);
            /* every region 4 KiB aligned, data on a cluster boundary */
            T_EQ_INT(p.fat_lba % 8, 0);
            T_EQ_INT(p.fat_sectors % 8, 0);
            T_EQ_INT(p.root_lba % 8, 0);
            T_EQ_INT((p.data_lba - p.part_lba) % (p.sec_per_clus > 8 ? p.sec_per_clus : 8), 0);
            /* the FAT maps every cluster, and the clusters fit the partition */
            T_CHECK((uint64_t)p.fat_sectors * 512 / (p.fat_bits / 8) >= p.clusters + 2ull);
            T_CHECK((uint64_t)p.data_lba + (uint64_t)p.clusters * p.sec_per_clus <= p.part_lba + (uint64_t)p.part_sectors);
            T_CHECK((uint64_t)p.part_lba + p.part_sectors <= sizes[i]);
        }
    }
}

static void test_plan_numbers(void) {
    card_plan_t p;
    /* default on 8 GB: exactly 4 GiB, 4 KiB clusters */
    T_EQ_INT(card_plan(0, S_8GB, &p), 0);
    T_EQ_INT(p.part_sectors, 8388608);
    T_EQ_INT(p.sec_per_clus, 8);
    T_EQ_INT(p.reserved, 32);
    T_EQ_INT(p.fat_sectors, 8192);
    T_EQ_INT(p.data_lba, 2048 + 32 + 2 * 8192);
    T_EQ_INT(p.clusters, 1046524);
    /* old machine on 32 GB: 1945 MiB, 32 KiB clusters, data on a 32 KiB boundary */
    T_EQ_INT(card_plan(1, S_32GB, &p), 0);
    T_EQ_INT(p.part_sectors, 3983360);
    T_EQ_INT(CARD_P1_MAX_SECTORS * 512, 1945ull * 1024 * 1024);
    T_CHECK(CARD_P1_MAX_SECTORS * 512 <= 19ull * 1024 * 1024 * 1024 / 10);
    T_EQ_INT(p.sec_per_clus, 64);
    T_EQ_INT(p.fat_sectors, 248);
    T_EQ_INT(p.reserved, 48);
    T_EQ_INT(p.root_sectors, 32);
    T_EQ_INT(p.root_lba, 2048 + 48 + 2 * 248);
    T_EQ_INT(p.data_lba, 2048 + 576);
    T_EQ_INT(p.clusters, 62231);
    /* 64 MiB: the clusters shrink so the FAT type stays valid */
    T_EQ_INT(card_plan(0, S_64MIB, &p), 0);
    T_EQ_INT(p.part_sectors, 129024);
    T_EQ_INT(p.sec_per_clus, 1);
    T_EQ_INT(p.clusters, 126976);
    T_EQ_INT(card_plan(1, S_64MIB, &p), 0);
    T_EQ_INT(p.sec_per_clus, 16);
    T_EQ_INT(p.reserved, 16);
    T_EQ_INT(p.clusters, 8057);
    /* 2 GB: the whole card minus 1 MiB, rounded down to 4 KiB */
    T_EQ_INT(card_plan(0, S_2GB, &p), 0);
    T_EQ_INT(p.part_sectors, (S_2GB - 2048) / 8 * 8);
    T_EQ_INT(p.sec_per_clus, 8);
    T_EQ_INT(card_plan(1, S_2GB, &p), 0);
    T_EQ_INT(p.sec_per_clus, 64);
    /* refusals */
    T_EQ_INT(card_plan(0, S_64MIB - 1, &p), -1);
    T_EQ_INT(card_plan(2, S_8GB, &p), -1);
    T_EQ_INT(card_plan(-1, S_8GB, &p), -1);
    T_EQ_INT(card_plan(0, S_8GB, NULL), -1);
}

static void test_sectors(void) {
    uint8_t s[512];
    card_plan_t p;
    /* MBR */
    T_EQ_INT(card_plan(0, S_32GB, &p), 0);
    T_EQ_INT(card_mbr(&p, 0x12345678, s), 0);
    T_EQ_INT(s[510], 0x55); T_EQ_INT(s[511], 0xAA);
    T_EQ_INT(r32(s + 440), 0x12345678);
    T_EQ_INT(s[446], 0); T_EQ_INT(s[446 + 4], 0x0C);
    T_EQ_INT(r32(s + 446 + 8), 2048); T_EQ_INT(r32(s + 446 + 12), 8388608);
    for (int i = 462; i < 510; i++) T_CHECK(s[i] == 0);    /* entries 2..4 empty: the rest is unused */
    /* FAT32 boot sector */
    T_EQ_INT(card_vbr(&p, 0xCAFEF00D, "SILBAPSTICK", s), 0);
    T_EQ_INT(s[0], 0xEB); T_EQ_INT(s[1], 0x58); T_EQ_INT(s[2], 0x90);
    T_CHECK(memcmp(s + 3, "MSWIN4.1", 8) == 0);
    T_EQ_INT(r16(s + 11), 512); T_EQ_INT(s[13], 8); T_EQ_INT(r16(s + 14), 32); T_EQ_INT(s[16], 2);
    T_EQ_INT(r16(s + 17), 0); T_EQ_INT(r16(s + 19), 0); T_EQ_INT(s[21], 0xF8); T_EQ_INT(r16(s + 22), 0);
    T_EQ_INT(r32(s + 28), 2048); T_EQ_INT(r32(s + 32), 8388608); T_EQ_INT(r32(s + 36), 8192);
    T_EQ_INT(r16(s + 40), 0); T_EQ_INT(r16(s + 42), 0);
    T_EQ_INT(r32(s + 44), 2); T_EQ_INT(r16(s + 48), 1); T_EQ_INT(r16(s + 50), 6);
    T_EQ_INT(s[64], 0x80); T_EQ_INT(s[66], 0x29); T_EQ_INT(r32(s + 67), 0xCAFEF00D);
    T_CHECK(memcmp(s + 71, "SILBAPSTICK", 11) == 0);
    T_CHECK(memcmp(s + 82, "FAT32   ", 8) == 0);
    T_EQ_INT(s[510], 0x55); T_EQ_INT(s[511], 0xAA);
    /* FSInfo */
    T_EQ_INT(card_fsinfo(&p, s), 0);
    T_EQ_INT(r32(s), 0x41615252); T_EQ_INT(r32(s + 484), 0x61417272);
    T_EQ_INT(r32(s + 488), p.clusters - 1); T_EQ_INT(r32(s + 492), 3);
    T_EQ_INT(s[510], 0x55); T_EQ_INT(s[511], 0xAA);
    /* FAT32 first FAT sector */
    T_EQ_INT(card_fat_first_sector(&p, s), 0);
    T_EQ_INT(r32(s), 0x0FFFFFF8); T_EQ_INT(r32(s + 4), 0x0FFFFFFF); T_EQ_INT(r32(s + 8), 0x0FFFFFFF);
    T_EQ_INT(r32(s + 12), 0);
    /* root label */
    T_EQ_INT(card_root_first_sector(&p, "SILBAPSTICK", s), 0);
    T_CHECK(memcmp(s, "SILBAPSTICK", 11) == 0); T_EQ_INT(s[11], 0x08); T_EQ_INT(s[32], 0);

    /* FAT16 */
    T_EQ_INT(card_plan(1, S_32GB, &p), 0);
    T_EQ_INT(card_mbr(&p, 0, s), 0);
    T_EQ_INT(s[446 + 4], 0x0E); T_EQ_INT(r32(s + 446 + 12), 3983360);
    T_EQ_INT(card_vbr(&p, 7, "OLD", s), 0);
    T_EQ_INT(s[0], 0xEB); T_EQ_INT(s[1], 0x3C);
    T_EQ_INT(r16(s + 11), 512); T_EQ_INT(s[13], 64); T_EQ_INT(r16(s + 14), 48); T_EQ_INT(s[16], 2);
    T_EQ_INT(r16(s + 17), 512); T_EQ_INT(r16(s + 19), 0); T_EQ_INT(s[21], 0xF8); T_EQ_INT(r16(s + 22), 248);
    T_EQ_INT(r32(s + 28), 2048); T_EQ_INT(r32(s + 32), 3983360);
    T_EQ_INT(s[36], 0x80); T_EQ_INT(s[38], 0x29); T_EQ_INT(r32(s + 39), 7);
    T_CHECK(memcmp(s + 43, "OLD        ", 11) == 0);
    T_CHECK(memcmp(s + 54, "FAT16   ", 8) == 0);
    T_EQ_INT(s[510], 0x55); T_EQ_INT(s[511], 0xAA);
    T_EQ_INT(card_fsinfo(&p, s), -1);
    T_EQ_INT(card_fat_first_sector(&p, s), 0);
    T_EQ_INT(r16(s), 0xFFF8); T_EQ_INT(r16(s + 2), 0xFFFF); T_EQ_INT(r16(s + 4), 0);
    T_EQ_INT(card_vbr(&p, 0, NULL, s), 0);
    T_CHECK(memcmp(s + 43, "NO NAME    ", 11) == 0);
    T_EQ_INT(card_root_first_sector(&p, NULL, s), 0);
    T_EQ_INT(s[0], 0); T_EQ_INT(s[11], 0);
    T_EQ_INT(card_mbr(NULL, 0, s), -1);
}

/* A whole card in memory, prepared by following card_write_list over garbage. */
typedef struct { uint8_t *b; uint64_t sectors; } img_t;

static int prepare(img_t *im, int prof) {
    card_plan_t p;
    if (card_plan(prof, im->sectors, &p)) return -1;
    card_write_t w[CARD_WRITES_MAX];
    int n = card_write_list(&p, w, CARD_WRITES_MAX);
    if (n <= 0) return -1;
    for (int i = 0; i < n; i++) {
        uint8_t *dst = im->b + (uint64_t)w[i].lba * 512;
        if ((uint64_t)w[i].lba + w[i].count > im->sectors) return -1;
        switch (w[i].kind) {
        case CARD_W_ZERO: memset(dst, 0, (size_t)w[i].count * 512); break;
        case CARD_W_MBR: card_mbr(&p, 0x5117BA90, dst); break;
        case CARD_W_VBR: case CARD_W_VBR_BACKUP: card_vbr(&p, 0x1234ABCD, "SILBAPSTICK", dst); break;
        case CARD_W_FSINFO: case CARD_W_FSINFO_BACKUP: card_fsinfo(&p, dst); break;
        case CARD_W_FAT_FIRST: card_fat_first_sector(&p, dst); break;
        case CARD_W_ROOT_FIRST: card_root_first_sector(&p, "SILBAPSTICK", dst); break;
        default: return -1;
        }
    }
    return n;
}

static int all_zero(const uint8_t *p, size_t len) {
    for (size_t i = 0; i < len; i++) if (p[i]) return 0;
    return 1;
}

static void test_image_round_trip(void) {
    img_t im = { malloc(S_64MIB * 512), S_64MIB };
    T_CHECK(im.b != NULL);
    if (!im.b) return;
    for (int prof = 0; prof < 2; prof++) {
        memset(im.b, 0xA5, S_64MIB * 512);
        int n = prepare(&im, prof);
        T_EQ_INT(n, prof ? 8 : 11);
        card_plan_t p;
        card_plan(prof, S_64MIB, &p);
        uint32_t lba = 0;
        T_EQ_INT(card_vbr_lba(im.b, &lba), 1);
        T_EQ_INT(lba, 2048);
        card_class_t c;
        T_EQ_INT(card_classify(im.b, im.b + (uint64_t)lba * 512, S_64MIB * 512, &c), CARD_OK);
        T_EQ_INT(c.profile, prof);
        T_EQ_INT(c.part_sectors, p.part_sectors);
        T_EQ_INT(c.exposed_bytes, (uint64_t)p.part_sectors * 512);
        T_CHECK(all_zero(im.b + 512, (2048 - 1) * 512));                     /* the gap */
        const uint8_t *fat1 = im.b + (uint64_t)p.fat_lba * 512, *fat2 = fat1 + (uint64_t)p.fat_sectors * 512;
        T_CHECK(memcmp(fat1, fat2, (size_t)p.fat_sectors * 512) == 0);       /* two equal FATs */
        T_EQ_INT(fat1[0], 0xF8);
        T_CHECK(all_zero(fat1 + (prof ? 4 : 12), (size_t)p.fat_sectors * 512 - (prof ? 4 : 12)));
        uint32_t root_len = prof ? p.root_sectors : p.sec_per_clus;
        const uint8_t *root = im.b + (uint64_t)p.root_lba * 512;
        T_CHECK(memcmp(root, "SILBAPSTICK", 11) == 0);
        T_CHECK(all_zero(root + 32, (size_t)root_len * 512 - 32));
        if (!prof) {
            const uint8_t *part = im.b + 2048ull * 512;
            T_CHECK(memcmp(part, part + 6 * 512, 512) == 0);               /* backup boot sector */
            T_CHECK(memcmp(part + 512, part + 7 * 512, 512) == 0);         /* backup FSInfo */
            T_CHECK(all_zero(part + 2 * 512, 4 * 512));
        }
        /* data area after the root is not the formatter's business: still garbage */
        T_EQ_INT(im.b[(uint64_t)(p.root_lba + root_len) * 512], 0xA5);
        T_CHECK(all_zero(im.b + (S_64MIB - 1) * 512, 512));          /* the last sector: a GPT backup header is gone */
    }
    free(im.b);
}

static void test_write_order(void) {
    card_plan_t p;
    card_write_t w[CARD_WRITES_MAX];
    T_EQ_INT(card_plan(0, S_8GB, &p), 0);
    int n = card_write_list(&p, w, CARD_WRITES_MAX);
    T_EQ_INT(n, 11);
    T_EQ_INT(w[0].kind, CARD_W_ZERO); T_EQ_INT(w[0].lba, 0); T_EQ_INT(w[0].count, 2048);
    T_EQ_INT(w[1].kind, CARD_W_ZERO); T_EQ_INT(w[1].lba, 2048);
    T_EQ_INT(w[1].count, p.data_lba + 8 - 2048);           /* reserved, FATs and the root cluster */
    T_EQ_INT(w[n - 2].kind, CARD_W_VBR);                    /* the boot sector next to last */
    T_EQ_INT(w[n - 1].kind, CARD_W_MBR);                    /* the table last */
    T_EQ_INT(card_write_list(&p, w, 4), -1);
}

static void test_classify(void) {
    uint8_t s0[512], v[512];
    card_plan_t p;
    card_class_t c;
    const uint64_t b32 = S_32GB * 512, b8 = S_8GB * 512;
    /* no card, read failures, a card below 64 MiB */
    T_EQ_INT(card_classify(NULL, NULL, 0, &c), CARD_NO_CARD);
    T_EQ_INT(card_classify(NULL, NULL, b32, &c), CARD_UNREADABLE);
    memset(s0, 0, 512);
    T_EQ_INT(card_classify(s0, NULL, b32, &c), CARD_UNREADABLE);         /* blank */
    T_EQ_INT(card_classify(s0, NULL, 32ull << 20, NULL), CARD_UNREADABLE);

    /* plan output round-trips as OK on every size and profile */
    for (int prof = 0; prof < 2; prof++)
        for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
            T_EQ_INT(card_plan(prof, sizes[i], &p), 0);
            card_mbr(&p, 1, s0);
            card_vbr(&p, 2, "X", v);
            T_EQ_INT(card_classify(s0, v, sizes[i] * 512, &c), CARD_OK);
            T_EQ_INT(c.profile, prof);
            /* the boot sector missing (read failed) */
            T_EQ_INT(card_classify(s0, NULL, sizes[i] * 512, &c), CARD_UNREADABLE);
            /* the boot sector of the other FAT type: broken */
            card_plan_t q;
            card_plan(!prof, sizes[i], &q);
            card_vbr(&q, 2, "X", v);
            T_EQ_INT(card_classify(s0, v, sizes[i] * 512, &c), CARD_FS_BROKEN);
            /* a zeroed boot sector (power cut while preparing) */
            memset(v, 0, 512);
            T_EQ_INT(card_classify(s0, v, sizes[i] * 512, &c), CARD_FS_BROKEN);
        }

    /* superfloppy: our FAT32 boot sector at LBA 0 */
    card_plan(0, S_32GB, &p);
    card_vbr(&p, 2, "X", s0);
    T_EQ_INT(card_classify(s0, NULL, b32, &c), CARD_FAT_NO_TABLE);
    uint32_t lba = 99;
    T_EQ_INT(card_vbr_lba(s0, &lba), 0);
    card_plan(1, S_32GB, &p);
    card_vbr(&p, 2, "X", s0);
    T_EQ_INT(card_classify(s0, NULL, b32, &c), CARD_FAT_NO_TABLE);

    /* exFAT / NTFS superfloppy */
    memset(s0, 0, 512);
    s0[0] = 0xEB; s0[1] = 0x76; s0[2] = 0x90; memcpy(s0 + 3, "EXFAT   ", 8);
    s0[510] = 0x55; s0[511] = 0xAA;
    T_EQ_INT(card_classify(s0, NULL, b32, &c), CARD_EXFAT_OR_NTFS);
    memcpy(s0 + 3, "NTFS    ", 8);
    T_EQ_INT(card_classify(s0, NULL, b32, &c), CARD_EXFAT_OR_NTFS);

    /* a factory exFAT card: MBR type 0x07 at LBA 32768 */
    uint8_t mbr[512];
    memset(mbr, 0, 512);
    mbr[510] = 0x55; mbr[511] = 0xAA;
    mbr[446 + 4] = 0x07; w32(mbr + 446 + 8, 32768); w32(mbr + 446 + 12, (uint32_t)(S_32GB - 32768));
    T_EQ_INT(card_classify(mbr, NULL, b32, &c), CARD_EXFAT_OR_NTFS);
    T_EQ_INT(card_vbr_lba(mbr, &lba), 0);
    /* type 0x0C whose boot sector is exFAT (someone reformatted without fixing the table) */
    card_plan(0, S_8GB, &p);
    card_mbr(&p, 0, mbr);
    memset(v, 0, 512);
    memcpy(v + 3, "EXFAT   ", 8); v[510] = 0x55; v[511] = 0xAA;
    T_EQ_INT(card_classify(mbr, v, b8, &c), CARD_EXFAT_OR_NTFS);

    /* GPT protective MBR */
    memset(mbr, 0, 512);
    mbr[510] = 0x55; mbr[511] = 0xAA;
    mbr[446 + 4] = 0xEE; w32(mbr + 446 + 8, 1); w32(mbr + 446 + 12, 0xFFFFFFFF);
    T_EQ_INT(card_classify(mbr, NULL, b32, &c), CARD_OTHER_TABLE);
    /* FAT16 CHS type 0x06 (a factory 2 GB card), Linux 0x83, empty entry 0 */
    mbr[446 + 4] = 0x06; w32(mbr + 446 + 8, 2048); w32(mbr + 446 + 12, 100000);
    T_EQ_INT(card_classify(mbr, NULL, b32, &c), CARD_OTHER_TABLE);
    mbr[446 + 4] = 0x83;
    T_EQ_INT(card_classify(mbr, NULL, b32, &c), CARD_OTHER_TABLE);
    mbr[446 + 4] = 0x00;
    T_EQ_INT(card_classify(mbr, NULL, b32, &c), CARD_OTHER_TABLE);
    /* 0x0C below LBA 2048 (old DOS layout at 63): partition_card refuses it */
    mbr[446 + 4] = 0x0C; w32(mbr + 446 + 8, 63);
    T_EQ_INT(card_classify(mbr, NULL, b32, &c), CARD_OTHER_TABLE);
    /* 0x0C claiming more than the card / zero length */
    w32(mbr + 446 + 8, 2048); w32(mbr + 446 + 12, (uint32_t)S_32GB);
    T_EQ_INT(card_classify(mbr, NULL, b32, &c), CARD_FS_BROKEN);
    w32(mbr + 446 + 12, 0);
    T_EQ_INT(card_classify(mbr, NULL, b32, &c), CARD_FS_BROKEN);

    /* too big: the old 16 GiB mkcard layout, and a factory FAT32 32 GB card at LBA 8192 */
    w32(mbr + 446 + 8, 2048); w32(mbr + 446 + 12, 33554432);
    T_EQ_INT(card_classify(mbr, NULL, b32, &c), CARD_TOO_BIG);
    T_EQ_INT(c.profile, 0); T_EQ_INT(c.part_sectors, 33554432); T_EQ_INT(c.exposed_bytes, 0);
    w32(mbr + 446 + 8, 8192); w32(mbr + 446 + 12, (uint32_t)(S_32GB - 8192));
    T_EQ_INT(card_classify(mbr, NULL, b32, &c), CARD_TOO_BIG);
    /* the bounds are inclusive: exactly 4 GiB / 1945 MiB is fine, one sector more is not */
    w32(mbr + 446 + 8, 2048); w32(mbr + 446 + 12, (uint32_t)CARD_P0_MAX_SECTORS + 1);
    T_EQ_INT(card_classify(mbr, NULL, b32, &c), CARD_TOO_BIG);
    mbr[446 + 4] = 0x0E; w32(mbr + 446 + 12, (uint32_t)CARD_P1_MAX_SECTORS + 1);
    T_EQ_INT(card_classify(mbr, NULL, b32, &c), CARD_TOO_BIG);
    T_EQ_INT(c.profile, 1);

    /* a boot sector that claims more sectors than its partition */
    card_plan(0, S_8GB, &p);
    card_mbr(&p, 0, mbr);
    card_vbr(&p, 0, NULL, v);
    w32(mbr + 446 + 12, p.part_sectors - 8);
    T_EQ_INT(card_classify(mbr, v, b8, &c), CARD_FS_BROKEN);
    /* a non-512 sector size */
    card_mbr(&p, 0, mbr);
    v[11] = 0x00; v[12] = 0x10;
    T_EQ_INT(card_classify(mbr, v, b8, &c), CARD_FS_BROKEN);
    /* a FAT32 boot sector formatted by someone else (8 KiB clusters, smaller than the entry) is OK */
    card_vbr(&p, 0, NULL, v);
    v[13] = 16;
    T_EQ_INT(card_classify(mbr, v, b8, &c), CARD_OK);
}

/* --mbr <profile> <card sectors>: prints the MBR (disk id 0) as hex, for test_card_layout_mkcard.py. */
static int dump_mbr(int prof, const char *sectors) {
    card_plan_t p;
    uint8_t s[512];
    if (card_plan(prof, strtoull(sectors, NULL, 10), &p) || card_mbr(&p, 0, s)) return 2;
    printf("%u %u %u\n", (unsigned)p.mbr_type, (unsigned)p.part_lba, (unsigned)p.part_sectors);
    for (int i = 0; i < 512; i++) printf("%02x", s[i]);
    printf("\n");
    return 0;
}

/* --volume prof sectors path: writes the prepared volume (the partition only, as fsck.fat and mtools read it) into a
 * sparse file, for test_card_layout_fsck.py. */
static int dump_volume(int prof, const char *sectors, const char *path) {
    card_plan_t p;
    if (card_plan(prof, strtoull(sectors, NULL, 10), &p)) return 2;
    card_write_t w[CARD_WRITES_MAX];
    int n = card_write_list(&p, w, CARD_WRITES_MAX);
    FILE *f = fopen(path, "w+b");
    if (n <= 0 || !f) return 2;
    if (fseeko(f, (off_t)p.part_sectors * 512 - 1, SEEK_SET) || fputc(0, f) == EOF) return 2;
    static uint8_t zero[64 * 512], sec[512];
    for (int i = 0; i < n; i++) {
        if (w[i].lba < p.part_lba) continue;                         /* the MBR and the gap are not the volume */
        off_t at = (off_t)(w[i].lba - p.part_lba) * 512;
        if (w[i].kind == CARD_W_ZERO) {
            for (uint32_t k = 0; k < w[i].count; k += 64) {
                uint32_t c = w[i].count - k < 64 ? w[i].count - k : 64;
                if (fseeko(f, at + (off_t)k * 512, SEEK_SET) || fwrite(zero, 512, c, f) != c) return 2;
            }
            continue;
        }
        memset(sec, 0, sizeof sec);
        switch (w[i].kind) {
        case CARD_W_VBR: case CARD_W_VBR_BACKUP: card_vbr(&p, 0x1234ABCD, "HOOPLOOP   ", sec); break;
        case CARD_W_FSINFO: case CARD_W_FSINFO_BACKUP: card_fsinfo(&p, sec); break;
        case CARD_W_FAT_FIRST: card_fat_first_sector(&p, sec); break;
        case CARD_W_ROOT_FIRST: card_root_first_sector(&p, "HOOPLOOP   ", sec); break;
        default: return 2;
        }
        if (fseeko(f, at, SEEK_SET) || fwrite(sec, 512, 1, f) != 1) return 2;
    }
    return fclose(f) ? 2 : 0;
}

/* Review I6: READ_TEST ignores the reads that come with the re-attach (enumeration, mount: within the settle time) and
 * reads of the root's first cluster; a read past it after the settle time counts; 60 s without one is "not read". */
static void test_read_test_ignores_enumeration_reads(void) {
    T_EQ_INT(card_rt_watch_lba(16384, 8), 16392);
    uint32_t t0 = 50000;
    T_EQ_INT(card_rt_result(t0, t0 + 1000, 0), 0);
    T_EQ_INT(card_rt_result(t0, t0 + 2000, t0 + 800), 0);          /* the host enumerating after the re-attach */
    T_EQ_INT(card_rt_result(t0, t0 + 9000, t0 + 800), 0);          /* still only that */
    T_EQ_INT(card_rt_result(t0, t0 + 9000, t0 - 500), 0);          /* before the start */
    T_EQ_INT(card_rt_result(t0, t0 + 9000, t0 + 8000), 1);         /* the person opened the USB list */
    T_EQ_INT(card_rt_result(t0, t0 + CARD_RT_LIMIT_MS + 1, t0 + 900), 2);
    T_EQ_INT(card_rt_result(0xFFFFF000u, 0x2000u, 0x1000u), 1);    /* across the 32-bit wrap */
}

/* A 128 GB card (250,000,000 sectors) and the three ways a computer formats it, and the state the protocol reports
 * for each, mounted or not, volume usable or not. */
#define S_128GB  250000000ull
static void test_128gb_states(void) {
    uint8_t s0[512], v[512];
    card_class_t c;
    card_plan_t p;
    const uint64_t bytes = S_128GB * 512;
    /* MBR, one FAT32 (0x0C) partition from LBA 2048 to the end: bigger than the 4 GiB profile */
    memset(s0, 0, 512);
    s0[510] = 0x55; s0[511] = 0xAA;
    s0[446 + 4] = 0x0C; w32(s0 + 446 + 8, 2048); w32(s0 + 446 + 12, (uint32_t)(S_128GB - 2048));
    int raw_mbr = card_classify(s0, NULL, bytes, &c);
    T_EQ_INT(raw_mbr, CARD_TOO_BIG);
    /* GPT (a protective MBR) */
    memset(s0, 0, 512);
    s0[510] = 0x55; s0[511] = 0xAA;
    s0[446 + 4] = 0xEE; w32(s0 + 446 + 8, 1); w32(s0 + 446 + 12, 0xFFFFFFFFu);
    int raw_gpt = card_classify(s0, NULL, bytes, &c);
    T_EQ_INT(raw_gpt, CARD_OTHER_TABLE);
    /* a superfloppy: the FAT32 boot sector at LBA 0 */
    card_plan(0, S_8GB, &p);
    card_vbr(&p, 2, "X", s0);
    int raw_flop = card_classify(s0, NULL, bytes, &c);
    T_EQ_INT(raw_flop, CARD_FAT_NO_TABLE);

    /* the state reported, every class against every mount situation */
    for (int raw = CARD_NO_CARD; raw <= CARD_FS_BROKEN; raw++) {
        T_EQ_INT(card_state_report(false, false, raw), raw);        /* not mounted: the classification */
        T_EQ_INT(card_state_report(false, true, raw), raw);
        T_EQ_INT(card_state_report(true, true, raw), CARD_OK);      /* mounted and usable: OK */
        /* mounted, volume not usable: the needs-prep classes stay, everything else is FS_BROKEN */
        int want = raw >= CARD_UNREADABLE && raw <= CARD_TOO_BIG ? raw : CARD_FS_BROKEN;
        T_EQ_INT(card_state_report(true, false, raw), want);
    }
    T_EQ_INT(card_state_report(true, false, raw_mbr), CARD_TOO_BIG);
    T_EQ_INT(card_state_report(true, false, raw_gpt), CARD_OTHER_TABLE);
    T_EQ_INT(card_state_report(true, false, raw_flop), CARD_FAT_NO_TABLE);
    T_EQ_INT(card_state_report(true, false, CARD_OK), CARD_FS_BROKEN);   /* type and size fine, the file system failed */

    /* preparing it: the default profile is a 4 GiB FAT32 at LBA 2048, which classifies as OK */
    T_EQ_INT(card_plan(0, S_128GB, &p), 0);
    T_EQ_INT(p.part_lba, 2048);
    T_EQ_INT(p.part_sectors, 8388608);
    T_EQ_INT(p.fat_bits, 32);
    card_mbr(&p, 1, s0);
    card_vbr(&p, 2, "X", v);
    T_EQ_INT(card_classify(s0, v, bytes, &c), CARD_OK);
}

int main(int argc, char **argv) {
    if (argc == 4 && strcmp(argv[1], "--mbr") == 0) return dump_mbr(atoi(argv[2]), argv[3]);
    if (argc == 5 && strcmp(argv[1], "--volume") == 0) return dump_volume(atoi(argv[2]), argv[3], argv[4]);
    T_RUN(test_plan_limits);
    T_RUN(test_read_test_ignores_enumeration_reads);
    T_RUN(test_plan_numbers);
    T_RUN(test_sectors);
    T_RUN(test_write_order);
    T_RUN(test_image_round_trip);
    T_RUN(test_classify);
    T_RUN(test_128gb_states);
    T_DONE();
}
