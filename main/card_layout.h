#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Card layout: what is on a card (classify) and what the stick writes when it prepares one (plan, MBR,
 * boot sector, FSInfo, first FAT sector, root label, and the list of sector writes). Pure C99: no I/O, no
 * ESP-IDF, host-tested. Design: docs/app-link/design.md D3, section 5.6, stage 5.
 *
 * Layout the stick writes (512-byte sectors):
 *   LBA 0          MBR, entry 0 only (status 0, CHS fields zero, as tools/mkcard.py writes it)
 *   LBA 1..2047    zero
 *   LBA 2048..     partition 1: FAT32 (type 0x0C) or FAT16 (type 0x0E), two FATs, every region 4 KiB aligned
 *   the rest       left unused (D3)
 */

#define CARD_SECTOR          512u
#define CARD_PART_LBA        2048u                         /* 1 MiB */
#define CARD_ALIGN_SECTORS   8u                            /* 4 KiB */
#define CARD_MIN_BYTES       (64ull * 1024 * 1024)         /* smaller cards are refused */
#define CARD_P0_MAX_SECTORS  (4ull * 1024 * 1024 * 1024 / CARD_SECTOR)   /* 4 GiB = 8388608 sectors */
/* "1.9 GiB": 1.9 * 1024^3 bytes rounded down to a whole MiB = 1945 MiB = 3983360 sectors. */
#define CARD_P1_MAX_SECTORS  (1945ull * 1024 * 1024 / CARD_SECTOR)

#define CARD_MBR_FAT32_LBA   0x0C
#define CARD_MBR_FAT16_LBA   0x0E

/* Card states, design 5.6. The numbers are wire values. */
enum {
    CARD_NO_CARD = 0,
    CARD_OK = 1,
    CARD_UNREADABLE = 2,      /* sector 0 / the boot sector could not be read, nothing recognisable, or < 64 MiB */
    CARD_EXFAT_OR_NTFS = 3,
    CARD_FAT_NO_TABLE = 4,    /* superfloppy: a FAT boot sector at LBA 0 */
    CARD_OTHER_TABLE = 5,     /* GPT protective 0xEE, any other partition type, or entry 0 below LBA 2048 */
    CARD_TOO_BIG = 6,         /* accepted type, partition larger than its profile allows */
    CARD_FS_BROKEN = 7        /* accepted type, but the entry or its boot sector does not hold up */
};

/* Profiles, D3. The numbers are wire values (CARD_PREPARE). */
enum {
    CARD_PROFILE_DEFAULT = 0, /* FAT32, min(card - 1 MiB, 4 GiB), 4 KiB clusters */
    CARD_PROFILE_OLD = 1      /* FAT16, min(card - 1 MiB, 1945 MiB), 32 KiB clusters, 512 root entries */
};

typedef struct {
    int state;                /* CARD_* state */
    int profile;              /* profile of the partition type when state is OK or TOO_BIG, else -1 */
    uint32_t part_lba;        /* entry 0, when the MBR has one */
    uint32_t part_sectors;
    uint64_t exposed_bytes;   /* part_sectors * 512 when OK, else 0 */
} card_class_t;

/* The state the protocol reports (design 5.6), from what the refresh task knows: sd_ok = a card is in the slot and
 * the stick mounted it (a volume is served), fs_ok = that volume is usable, raw = the last classification of the
 * card (card_classify). A usable volume is OK. A card that is not mounted reports its classification. A card that
 * is served but whose volume is not usable reports the needs-prep class (2..6) when the classification says the
 * card's type or size is the problem, so the app can offer to prepare it; FS_BROKEN (7) only when the type and
 * size are acceptable and the file system itself did not hold up (or nothing better is known). */
uint8_t card_state_report(bool sd_ok, bool fs_ok, int raw);

/* Where the boot sector of partition 1 is, for the caller to read before card_classify.
 * Returns 1 with *lba set when sector0 holds an MBR (0x55AA, not itself a boot sector) whose entry 0 is a FAT
 * type; 0 when there is nothing to read. */
int card_vbr_lba(const uint8_t sector0[512], uint32_t *lba);

/* Classifies a card. sector0 = LBA 0, NULL when there is no card (card_bytes == 0 -> NO_CARD) or the read
 * failed (-> UNREADABLE). vbr = the sector at card_vbr_lba, NULL when it was not or could not be read
 * (-> UNREADABLE if it was needed). OK means: partition_card.c's rules (MBR signature, entry 0 at LBA >= 2048,
 * non-empty, inside the card) with type 0x0C or 0x0E, the entry within its profile's size bound, and a FAT
 * boot sector of the matching FAT type that fits the entry. Returns the state; *out may be NULL. */
int card_classify(const uint8_t sector0[512], const uint8_t *vbr, uint64_t card_bytes, card_class_t *out);

/* Before preparing a card the stick could not mount (review-5 MUST-2): does the FAT or exFAT file system at LBA 0, or
 * at MBR entry 0 whatever its type, hold anything in its root folder but the volume label? buf holds sector 0 on
 * entry and is used for the reads. 1 = yes, or a read failed, or no end of the folder was seen (do not format);
 * 0 = empty; 2 = no FAT/exFAT boot sector there (blank, NTFS, GPT, unknown). rd returns 0 when the read succeeded. */
typedef int (*card_read_fn)(void *ctx, uint32_t lba, uint8_t out[512]);
int card_root_has_files(card_read_fn rd, void *ctx, uint8_t buf[512]);
/* The 0 above also meant "no FAT/exFAT volume here"; that is now 2 (blank, NTFS, GPT, anything unreadable to us):
 * the caller then asks card_blank, and a card that is not blank may hold data it cannot see. */
/* 1 when sector 0 is an MBR (0x55AA) whose entries 1..3 are not empty (a type, a start or a size): another partition
 * the stick does not look at, which may hold data. */
int card_other_partitions(const uint8_t mbr[512]);
/* 1 when LBA 0, 1, 2048 and the last LBA are each all 0x00 or all 0xFF (and readable); buf is scratch. */
int card_blank(card_read_fn rd, void *ctx, uint32_t card_sectors, uint8_t buf[512]);

typedef struct {
    int profile;
    int fat_bits;             /* 16 or 32 */
    uint8_t mbr_type;         /* 0x0C or 0x0E */
    uint32_t part_lba;        /* absolute */
    uint32_t part_sectors;
    uint16_t reserved;        /* reserved sectors (boot sector included) */
    uint8_t  sec_per_clus;
    uint8_t  fat_count;       /* 2 */
    uint32_t fat_sectors;     /* per FAT */
    uint16_t root_entries;    /* FAT16: 512, FAT32: 0 */
    uint32_t root_sectors;    /* FAT16 root directory sectors (32), FAT32: 0 */
    uint32_t fat_lba;         /* absolute LBA of FAT 1 */
    uint32_t root_lba;        /* absolute: FAT16 root directory, FAT32 cluster 2 */
    uint32_t data_lba;        /* absolute LBA of cluster 2 */
    uint32_t clusters;        /* data clusters */
    uint32_t card_sectors;    /* the whole card: its last sector is zeroed (a GPT backup header must not survive) */
} card_plan_t;

/* Plans a profile on a card of card_sectors 512-byte sectors. The partition is min(profile size,
 * (card_sectors - 2048) rounded down to 4 KiB). The cluster size is the profile's, halved while the cluster
 * count would fall below the FAT type's minimum (+16 margin), so a 64 MiB card still gets a valid FAT32 / FAT16.
 * Returns 0, or -1 for an unknown profile, a card below 64 MiB, or no valid layout. */
int card_plan(int profile, uint64_t card_sectors, card_plan_t *out);

/* Sector builders. Each fills all 512 bytes. Return 0, or -1 on a bad argument. */
int card_mbr(const card_plan_t *p, uint32_t disk_id, uint8_t out[512]);
/* label11: 11 bytes, space padded, as it goes in the BPB; NULL -> "NO NAME    ". */
int card_vbr(const card_plan_t *p, uint32_t serial, const char *label11, uint8_t out[512]);
int card_fsinfo(const card_plan_t *p, uint8_t out[512]);                 /* FAT32 only */
int card_fat_first_sector(const card_plan_t *p, uint8_t out[512]);
/* First root directory sector with the volume label entry (what Windows shows); label11 NULL -> zeros. */
int card_root_first_sector(const card_plan_t *p, const char *label11, uint8_t out[512]);

/* What the formatter writes, in this order. A ZERO op covers count sectors; every other op is one sector
 * whose content comes from the builder of its kind (VBR_BACKUP = card_vbr, FSINFO_BACKUP = card_fsinfo).
 * The order makes an interrupted preparation look unprepared: LBA 0 is zeroed first and the MBR is written last. */
enum {
    CARD_W_ZERO = 0,
    CARD_W_MBR,
    CARD_W_VBR,
    CARD_W_VBR_BACKUP,
    CARD_W_FSINFO,
    CARD_W_FSINFO_BACKUP,
    CARD_W_FAT_FIRST,
    CARD_W_ROOT_FIRST
};

typedef struct {
    int kind;
    uint32_t lba;             /* absolute */
    uint32_t count;           /* sectors; 1 for every kind except ZERO */
} card_write_t;

#define CARD_WRITES_MAX 16

/* Fills out[] and returns the number of ops, or -1 when max is too small or the plan is bad. */
int card_write_list(const card_plan_t *p, card_write_t *out, int max);

/* ---- READ_TEST (protocol.md 4.4; review I6) ----
 * "The machine read the disk" means a READ10 beyond the root directory's first cluster (data LBA + one cluster),
 * at least CARD_RT_SETTLE_MS after the start: enumeration and mounting read the MBR, the VBR, the FAT and the root's
 * first cluster on their own within about a second of the re-attach, and must not count. The person opening the
 * machine's USB file list reads a folder (EMB/Embf) or a file entry past it. */
#define CARD_RT_SETTLE_MS 3000u
#define CARD_RT_LIMIT_MS  60000u
/* The first volume LBA that counts: data start + sectors per cluster. */
uint32_t card_rt_watch_lba(uint32_t data_lba, uint32_t sectors_per_cluster);
/* 0 waiting, 1 read, 2 not read in 60 s. deep_read_ms: the last READ10 at or past the watch LBA (0 = none). */
uint8_t card_rt_result(uint32_t start_ms, uint32_t now_ms, uint32_t deep_read_ms);
