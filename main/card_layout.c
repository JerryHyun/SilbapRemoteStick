#include "card_layout.h"
#include <string.h>

/* MBR: boot code 0..439, disk id 440..443, 4 entries of 16 bytes at 446, signature 0x55AA at 510. */
#define MBR_DISK_ID     440
#define MBR_PART_TABLE  446
#define MBR_TYPE_OFF    4
#define MBR_LBA_OFF     8
#define MBR_COUNT_OFF   12
#define MBR_TYPE_GPT    0xEE
#define MBR_TYPE_NTFS   0x07   /* also exFAT */

#define FAT16_MIN_CLUSTERS  4085u
#define FAT16_MAX_CLUSTERS  65524u
#define FAT32_MIN_CLUSTERS  65525u
#define FAT32_MAX_CLUSTERS  0x0FFFFFF5u
#define CLUSTER_MARGIN      16u      /* keep clear of the FAT type boundaries, as mkfs.fat does */
#define FAT16_ROOT_ENTRIES  512u
#define FAT32_RSVD          32u
#define FAT16_RSVD          8u
#define FAT32_FSINFO_REL    1u
#define FAT32_BACKUP_REL    6u
#define MEDIA_FIXED         0xF8

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static int has_sig(const uint8_t *s) { return s[510] == 0x55 && s[511] == 0xAA; }
static int is_pow2(uint32_t v) { return v && !(v & (v - 1)); }

/* ---- reading ---------------------------------------------------------------------------------------- */

static int is_exfat_or_ntfs(const uint8_t *s) {
    return memcmp(s + 3, "EXFAT   ", 8) == 0 || memcmp(s + 3, "NTFS    ", 8) == 0;
}

/* A FAT boot sector (any of FAT12/16/32) by its BPB, the way FatFs and the Linux msdos driver judge it.
 * Returns the FAT type (12, 16, 32) or 0; *tot gets the total sector count. */
static int fat_bpb_type(const uint8_t *s, uint32_t *tot) {
    if (!has_sig(s)) return 0;
    if (!(s[0] == 0xE9 || (s[0] == 0xEB && s[2] == 0x90))) return 0;
    uint32_t bps = le16(s + 11), spc = s[13], rsvd = le16(s + 14), nfats = s[16];
    uint32_t root = le16(s + 17), tot16 = le16(s + 19), fat16 = le16(s + 22);
    uint32_t tot32 = le32(s + 32), fat32 = le32(s + 36);
    uint8_t media = s[21];
    if (bps < 512 || bps > 4096 || !is_pow2(bps)) return 0;
    if (!is_pow2(spc) || rsvd == 0 || nfats < 1 || nfats > 2) return 0;
    if (!(media == 0xF0 || media >= 0xF8)) return 0;
    uint32_t total = tot16 ? tot16 : tot32;
    uint32_t fatsz = fat16 ? fat16 : fat32;
    if (total == 0 || fatsz == 0) return 0;
    uint64_t meta = (uint64_t)rsvd + (uint64_t)nfats * fatsz + ((uint64_t)root * 32 + bps - 1) / bps;
    if (meta >= total) return 0;
    uint64_t clusters = (total - meta) / spc;
    if (tot) *tot = total;
    if (clusters < FAT16_MIN_CLUSTERS) return 12;
    if (clusters < FAT32_MIN_CLUSTERS) return 16;
    /* FAT32 has no FAT16 size field and no fixed root directory */
    if (fat16 != 0 || root != 0) return 0;
    return 32;
}

static int accepted_type(uint8_t t) { return t == CARD_MBR_FAT32_LBA || t == CARD_MBR_FAT16_LBA; }

int card_vbr_lba(const uint8_t sector0[512], uint32_t *lba) {
    if (!sector0 || !lba) return 0;
    if (!has_sig(sector0) || fat_bpb_type(sector0, NULL) || is_exfat_or_ntfs(sector0)) return 0;
    const uint8_t *e = sector0 + MBR_PART_TABLE;
    if (!accepted_type(e[MBR_TYPE_OFF])) return 0;
    *lba = le32(e + MBR_LBA_OFF);
    return 1;
}

/* The sectors a card is judged blank by: LBA 0 (MBR or boot sector), LBA 1 (a GPT header), LBA 2048 (where the stick's
 * and most tools' first partition starts) and the last LBA (a GPT's backup header). Each must be all 0x00 or all 0xFF. */
int card_blank(card_read_fn rd, void *ctx, uint32_t card_sectors, uint8_t b[512]) {
    const uint32_t at[4] = { 0, 1, CARD_PART_LBA, card_sectors - 1 };
    for (int k = 0; k < 4; k++) {
        if (rd(ctx, at[k], b)) return 0;
        int i = 1;
        while (i < 512 && b[i] == b[0]) i++;
        if (i < 512 || (b[0] != 0x00 && b[0] != 0xFF)) return 0;
    }
    return 1;
}

int card_other_partitions(const uint8_t m[512]) {
    if (!has_sig(m)) return 0;
    for (int k = 1; k < 4; k++) {
        const uint8_t *e = m + MBR_PART_TABLE + 16 * k;
        if (e[MBR_TYPE_OFF] || le32(e + MBR_LBA_OFF) || le32(e + MBR_COUNT_OFF)) return 1;
    }
    return 0;
}

int card_root_has_files(card_read_fn rd, void *ctx, uint8_t b[512]) {
    uint32_t vbr = 0, first, sectors;
    if (!has_sig(b)) return 2;
    if (!fat_bpb_type(b, NULL) && !is_exfat_or_ntfs(b)) {             /* an MBR: entry 0's boot sector */
        if (!(vbr = le32(b + MBR_PART_TABLE + MBR_LBA_OFF))) return 2;
        if (rd(ctx, vbr, b)) return 1;
        if (!has_sig(b)) return 2;
    }
    int exfat = !memcmp(b + 3, "EXFAT   ", 8);
    if (exfat) {
        first = vbr + le32(b + 88) + ((le32(b + 96) - 2) << b[109]);
        sectors = 1u << b[109];
    } else {
        if (!fat_bpb_type(b, NULL) || le16(b + 11) != 512) return 2;     /* NTFS, or no FAT here */
        uint32_t spc = b[13], fsz = le16(b + 22) ? le16(b + 22) : le32(b + 36), nroot = le16(b + 17);
        uint32_t data = vbr + le16(b + 14) + b[16] * fsz;
        if (nroot) { first = data; sectors = (nroot * 32 + 511) / 512; }   /* FAT12/16: the fixed root */
        else { first = data + (le32(b + 44) - 2) * spc; sectors = spc; }  /* FAT32: the root's first cluster */
    }
    if (sectors > 64) sectors = 64;
    for (uint32_t s = 0; s < sectors; s++) {
        if (rd(ctx, first + s, b)) return 1;
        for (int i = 0; i < 512; i += 32) {
            const uint8_t *e = b + i;
            if (e[0] == 0) return 0;                                      /* the end of the folder */
            if (exfat ? e[0] != 0x85 : (e[0] == 0xE5 || e[11] == 0x0F || (e[11] & 0x08))) continue;   /* not a file or folder */
            if (((exfat ? e[4] : e[11]) & 6) == 6) continue;       /* hidden + system (System Volume Information): not the owner's */
            return 1;
        }
    }
    return 1;
}

static int classified(card_class_t *out, int state, int profile, uint32_t lba, uint32_t sectors) {
    if (out) {
        out->state = state;
        out->profile = profile;
        out->part_lba = lba;
        out->part_sectors = sectors;
        out->exposed_bytes = state == CARD_OK ? (uint64_t)sectors * CARD_SECTOR : 0;
    }
    return state;
}

int card_classify(const uint8_t sector0[512], const uint8_t *vbr, uint64_t card_bytes, card_class_t *out) {
    if (!sector0) return classified(out, card_bytes == 0 ? CARD_NO_CARD : CARD_UNREADABLE, -1, 0, 0);
    if (card_bytes < CARD_MIN_BYTES) return classified(out, CARD_UNREADABLE, -1, 0, 0);
    uint64_t card_sectors = card_bytes / CARD_SECTOR;

    /* A boot sector at LBA 0 first: its boot code area can look like a partition table. */
    if (is_exfat_or_ntfs(sector0)) return classified(out, CARD_EXFAT_OR_NTFS, -1, 0, 0);
    if (fat_bpb_type(sector0, NULL)) return classified(out, CARD_FAT_NO_TABLE, -1, 0, 0);
    if (!has_sig(sector0)) return classified(out, CARD_UNREADABLE, -1, 0, 0);

    /* Entry 0 only, as partition_card.c: the rest of the card is not ours to look at. */
    const uint8_t *e = sector0 + MBR_PART_TABLE;
    uint8_t type = e[MBR_TYPE_OFF];
    uint32_t first = le32(e + MBR_LBA_OFF), count = le32(e + MBR_COUNT_OFF);
    if (type == MBR_TYPE_NTFS) return classified(out, CARD_EXFAT_OR_NTFS, -1, first, count);
    if (!accepted_type(type) || first < CARD_PART_LBA) return classified(out, CARD_OTHER_TABLE, -1, first, count);
    if (count == 0 || (uint64_t)first + count > card_sectors) return classified(out, CARD_FS_BROKEN, -1, first, count);

    int profile = type == CARD_MBR_FAT32_LBA ? CARD_PROFILE_DEFAULT : CARD_PROFILE_OLD;
    uint64_t bound = profile == CARD_PROFILE_DEFAULT ? CARD_P0_MAX_SECTORS : CARD_P1_MAX_SECTORS;
    if (count > bound) return classified(out, CARD_TOO_BIG, profile, first, count);

    if (!vbr) return classified(out, CARD_UNREADABLE, -1, first, count);
    if (is_exfat_or_ntfs(vbr)) return classified(out, CARD_EXFAT_OR_NTFS, -1, first, count);
    uint32_t total = 0;
    int bits = fat_bpb_type(vbr, &total);
    int want = profile == CARD_PROFILE_DEFAULT ? 32 : 16;
    if (bits != want || le16(vbr + 11) != CARD_SECTOR || total > count)
        return classified(out, CARD_FS_BROKEN, -1, first, count);
    return classified(out, CARD_OK, profile, first, count);
}

uint8_t card_state_report(bool sd_ok, bool fs_ok, int raw) {
    if (!sd_ok) return (uint8_t)raw;
    if (fs_ok) return CARD_OK;
    return raw >= CARD_UNREADABLE && raw <= CARD_TOO_BIG ? (uint8_t)raw : CARD_FS_BROKEN;
}

/* ---- planning --------------------------------------------------------------------------------------- */

static uint32_t round_up(uint32_t v, uint32_t a) { return (v + a - 1) / a * a; }

/* Lays out total sectors with spc sectors per cluster. Returns the cluster count, 0 if nothing fits. */
static uint32_t lay_out(card_plan_t *p, uint32_t total, uint32_t spc) {
    uint32_t entry_bytes = p->fat_bits / 8;
    uint32_t rsvd = p->fat_bits == 32 ? FAT32_RSVD : FAT16_RSVD;
    uint32_t root = p->root_sectors;
    uint32_t fat = 0;
    for (;;) {   /* smallest FAT (in 4 KiB steps) that maps every cluster it leaves room for */
        uint64_t meta = (uint64_t)rsvd + root + 2ull * fat;
        if (meta >= total) return 0;
        uint64_t clusters = (total - meta) / spc;
        uint32_t need = round_up((uint32_t)(((clusters + 2) * entry_bytes + CARD_SECTOR - 1) / CARD_SECTOR),
                                 CARD_ALIGN_SECTORS);
        if (need <= fat) break;
        fat = need;
    }
    /* Start the data region on a cluster boundary (4 KiB at least); the padding goes to the reserved area,
     * which keeps the FATs 4 KiB aligned too since every other term is a multiple of 8 sectors. */
    uint32_t align = spc > CARD_ALIGN_SECTORS ? spc : CARD_ALIGN_SECTORS;
    uint32_t data_rel = rsvd + 2 * fat + root;
    rsvd += (align - data_rel % align) % align;
    data_rel = rsvd + 2 * fat + root;
    if (data_rel >= total || rsvd > 0xFFFF) return 0;
    p->reserved = (uint16_t)rsvd;
    p->sec_per_clus = (uint8_t)spc;
    p->fat_sectors = fat;
    p->fat_lba = p->part_lba + rsvd;
    p->data_lba = p->part_lba + data_rel;
    p->root_lba = p->fat_bits == 32 ? p->data_lba : p->fat_lba + 2 * fat;
    p->clusters = (total - data_rel) / spc;
    return p->clusters;
}

int card_plan(int profile, uint64_t card_sectors, card_plan_t *out) {
    if (!out || (profile != CARD_PROFILE_DEFAULT && profile != CARD_PROFILE_OLD)) return -1;
    if (card_sectors < CARD_MIN_BYTES / CARD_SECTOR) return -1;
    card_plan_t p;
    memset(&p, 0, sizeof p);
    p.profile = profile;
    p.card_sectors = (uint32_t)card_sectors;
    p.part_lba = CARD_PART_LBA;
    p.fat_count = 2;
    uint64_t avail = (card_sectors - CARD_PART_LBA) / CARD_ALIGN_SECTORS * CARD_ALIGN_SECTORS;
    uint32_t spc, min, max;
    uint64_t bound;
    if (profile == CARD_PROFILE_DEFAULT) {
        p.fat_bits = 32; p.mbr_type = CARD_MBR_FAT32_LBA;
        bound = CARD_P0_MAX_SECTORS; spc = 8;                  /* 4 KiB */
        min = FAT32_MIN_CLUSTERS; max = FAT32_MAX_CLUSTERS;
    } else {
        p.fat_bits = 16; p.mbr_type = CARD_MBR_FAT16_LBA;
        p.root_entries = FAT16_ROOT_ENTRIES; p.root_sectors = FAT16_ROOT_ENTRIES * 32 / CARD_SECTOR;
        bound = CARD_P1_MAX_SECTORS; spc = 64;                 /* 32 KiB */
        min = FAT16_MIN_CLUSTERS; max = FAT16_MAX_CLUSTERS;
    }
    p.part_sectors = (uint32_t)(avail < bound ? avail : bound);
    /* Small cards: halve the cluster until the count is a valid one for the FAT type. */
    for (; spc >= 1; spc /= 2) {
        uint32_t n = lay_out(&p, p.part_sectors, spc);
        if (n >= min + CLUSTER_MARGIN && n <= max - CLUSTER_MARGIN) { *out = p; return 0; }
        if (n > max) return -1;   /* a smaller cluster only makes more */
    }
    return -1;
}

/* ---- sectors ---------------------------------------------------------------------------------------- */

static int plan_ok(const card_plan_t *p) {
    return p && (p->fat_bits == 16 || p->fat_bits == 32) && p->part_sectors && p->sec_per_clus && p->fat_sectors;
}

int card_mbr(const card_plan_t *p, uint32_t disk_id, uint8_t out[512]) {
    if (!plan_ok(p) || !out) return -1;
    memset(out, 0, 512);
    put32(out + MBR_DISK_ID, disk_id);
    /* Entry 0 exactly as tools/mkcard.py _put_entry writes it: status 0, CHS fields 0. */
    uint8_t *e = out + MBR_PART_TABLE;
    e[MBR_TYPE_OFF] = p->mbr_type;
    put32(e + MBR_LBA_OFF, p->part_lba);
    put32(e + MBR_COUNT_OFF, p->part_sectors);
    out[510] = 0x55; out[511] = 0xAA;
    return 0;
}

static void put_label(uint8_t *dst, const char *label11) {
    const char *l = label11 ? label11 : "NO NAME    ";
    size_t i = 0;
    for (; i < 11 && l[i]; i++) dst[i] = (uint8_t)l[i];
    for (; i < 11; i++) dst[i] = ' ';
}

int card_vbr(const card_plan_t *p, uint32_t serial, const char *label11, uint8_t out[512]) {
    if (!plan_ok(p) || !out) return -1;
    memset(out, 0, 512);
    int f32 = p->fat_bits == 32;
    uint32_t code = f32 ? 0x5A : 0x3E;               /* first byte after the extended BPB */
    out[0] = 0xEB; out[1] = (uint8_t)(code - 2); out[2] = 0x90;
    memcpy(out + 3, "MSWIN4.1", 8);                  /* the OEM name the FAT spec recommends */
    put16(out + 11, CARD_SECTOR);
    out[13] = p->sec_per_clus;
    put16(out + 14, p->reserved);
    out[16] = p->fat_count;
    put16(out + 17, p->root_entries);
    if (!f32 && p->part_sectors < 0x10000) put16(out + 19, p->part_sectors);
    else put32(out + 32, p->part_sectors);
    out[21] = MEDIA_FIXED;
    put16(out + 24, 63);                             /* sectors per track, heads: the usual LBA geometry */
    put16(out + 26, 255);
    put32(out + 28, p->part_lba);                    /* hidden sectors */
    uint8_t *ext;
    if (f32) {
        put32(out + 36, p->fat_sectors);
        put32(out + 44, 2);                          /* root cluster */
        put16(out + 48, FAT32_FSINFO_REL);
        put16(out + 50, FAT32_BACKUP_REL);
        ext = out + 64;
    } else {
        put16(out + 22, p->fat_sectors);
        ext = out + 36;
    }
    ext[0] = 0x80;                                   /* drive number */
    ext[2] = 0x29;                                   /* extended boot signature */
    put32(ext + 3, serial);
    put_label(ext + 7, label11);
    memcpy(ext + 18, f32 ? "FAT32   " : "FAT16   ", 8);
    /* Not bootable: int 18h (no bootable disk), then spin. */
    out[code] = 0xCD; out[code + 1] = 0x18; out[code + 2] = 0xEB; out[code + 3] = 0xFE;
    out[510] = 0x55; out[511] = 0xAA;
    return 0;
}

int card_fsinfo(const card_plan_t *p, uint8_t out[512]) {
    if (!plan_ok(p) || !out || p->fat_bits != 32) return -1;
    memset(out, 0, 512);
    put32(out + 0, 0x41615252);                      /* "RRaA" */
    put32(out + 484, 0x61417272);                    /* "rrAa" */
    put32(out + 488, p->clusters - 1);               /* free: every cluster but the root's */
    put32(out + 492, 3);                             /* next free hint: after the root cluster */
    put32(out + 508, 0xAA550000);
    return 0;
}

int card_fat_first_sector(const card_plan_t *p, uint8_t out[512]) {
    if (!plan_ok(p) || !out) return -1;
    memset(out, 0, 512);
    if (p->fat_bits == 32) {
        put32(out + 0, 0x0FFFFF00u | MEDIA_FIXED);   /* entry 0: media byte */
        put32(out + 4, 0x0FFFFFFF);                  /* entry 1: EOC, clean-shutdown and no-error bits set */
        put32(out + 8, 0x0FFFFFFF);                  /* entry 2: the root directory, one cluster, EOC */
    } else {
        put16(out + 0, 0xFF00u | MEDIA_FIXED);
        put16(out + 2, 0xFFFF);
    }
    return 0;
}

int card_root_first_sector(const card_plan_t *p, const char *label11, uint8_t out[512]) {
    if (!plan_ok(p) || !out) return -1;
    memset(out, 0, 512);
    if (label11) {
        put_label(out, label11);
        out[11] = 0x08;                              /* ATTR_VOLUME_ID */
    }
    return 0;
}

/* ---- the formatter's list --------------------------------------------------------------------------- */

int card_write_list(const card_plan_t *p, card_write_t *out, int max) {
    if (!plan_ok(p) || !out || max < CARD_WRITES_MAX) return -1;
    int n = 0;
#define W(k, l, c) do { out[n].kind = (k); out[n].lba = (l); out[n].count = (c); n++; } while (0)
    uint32_t base = p->part_lba;
    uint32_t root_len = p->fat_bits == 32 ? p->sec_per_clus : p->root_sectors;
    W(CARD_W_ZERO, 0, base);                                     /* MBR and the gap: old table gone first */
    W(CARD_W_ZERO, base, p->root_lba + root_len - base);         /* reserved area, both FATs, root */
    W(CARD_W_ZERO, p->card_sectors - 1, 1);                      /* the last sector: a GPT's backup header */
    W(CARD_W_FAT_FIRST, p->fat_lba, 1);
    W(CARD_W_FAT_FIRST, p->fat_lba + p->fat_sectors, 1);
    W(CARD_W_ROOT_FIRST, p->root_lba, 1);
    if (p->fat_bits == 32) {
        W(CARD_W_FSINFO, base + FAT32_FSINFO_REL, 1);
        W(CARD_W_VBR_BACKUP, base + FAT32_BACKUP_REL, 1);
        W(CARD_W_FSINFO_BACKUP, base + FAT32_BACKUP_REL + FAT32_FSINFO_REL, 1);
    }
    W(CARD_W_VBR, base, 1);
    W(CARD_W_MBR, 0, 1);
#undef W
    return n;
}

uint32_t card_rt_watch_lba(uint32_t data_lba, uint32_t sectors_per_cluster) { return data_lba + sectors_per_cluster; }

uint8_t card_rt_result(uint32_t start_ms, uint32_t now_ms, uint32_t deep_read_ms) {
    if (deep_read_ms && (int32_t)(deep_read_ms - start_ms) >= (int32_t)CARD_RT_SETTLE_MS &&
        (int32_t)(now_ms - deep_read_ms) >= 0)
        return 1;
    return now_ms - start_ms > CARD_RT_LIMIT_MS ? 2 : 0;
}
