#pragma once
/* Metadata redo journal under FatFs (review-3 self-attack: torn sectors).
 *
 * The file commit and the directory changes (fcommit.c) are safe against a power cut between any two whole sector
 * writes. A card that loses power INSIDE a sector write can leave that sector half old and half new, or all 0xFF or
 * 0x00 (test_dirops DIROPS_TORN measured 1, 55 and 55 bad cut points of 499 without this layer): a torn FAT or
 * directory sector destroys entries no file-level recovery can bring back, and a sector holds the entries or FAT
 * links of other files too.
 *
 * This layer sits between FatFs and the card and turns every torn single-sector write into a whole one. FatFs writes
 * its FAT, directory, FSINFO and boot sectors one sector at a time through its window; those writes are held in RAM
 * (a "group") and served to reads from there. At FatFs's CTRL_SYNC (the end of every FatFs operation), when the group
 * is full, and before any multi-sector write (file data, which FatFs writes directly and which must not overtake the
 * metadata issued before it), the group is committed:
 *   1. the images are written to the journal area (outside the FAT volume), then its header: "HLMJ", sequence, count,
 *      the home LBAs, CRC-32 over header and images; then a sync;
 *   2. the images are written to their home sectors; sync;
 *   3. the header is cleared (one zeroed sector); sync.
 * At every mount (FatFs's disk_initialize) a header whose CRC is valid is replayed (step 2 again, then 3). A cut or
 * tear in step 1 leaves no valid header: the group never happened, and the home sectors are untouched. A cut or tear
 * in step 2 is repaired by the replay. A tear in step 3 leaves no valid header, and step 2 had finished. So each group
 * is all-or-nothing, groups land in the order FatFs issued them, and a single-sector write is never seen torn: the
 * whole-sector cut model the file-level recovery is proved against holds for metadata even on a card that tears.
 *
 * Not covered: multi-sector writes (file data, and FatFs zeroing a new folder cluster before it links it; both are
 * written before anything points at them, so a tear there is a cut before the step), reordering of writes inside the
 * card across a completed sync, damage to sectors other than the one being written. The journal area is device
 * sectors MJ_LBA .. MJ_LBA + MJ_SECTORS - 1 in the 1 MiB gap before the FAT partition (card_layout.h: the partition
 * starts at LBA 2048 or later). The stick's card preparation zeroes the gap, tools/mkcard.py does not: a stale or
 * foreign header there fails the CRC or the volume check and is never replayed.
 *
 * A card that leaves the stick with a valid header (a cut during steps 2-3) and is changed elsewhere (a PC, an older
 * firmware) before its next mount on the stick must not get the stale group written over those changes: once a
 * header is left, ANY later edit elsewhere is exposed, not only one made in the milliseconds of the commit (review-4
 * M1). So the journal keeps each home sector as it was before the group (its pre-image) next to its image, and the
 * replay first checks that the homes look like a cut of this group: a prefix holding their images, at most one sector
 * that is new bytes up to some byte and old bytes after it, or all 0x00 or 0xFF, or unreadable (the torn one), the
 * rest holding their pre-images exactly. Otherwise the journal is discarded (mj_mount 3) and the card stays as the
 * other computer left it (review-5 MUST-1: this holds for one-sector groups too). A replay marker (the header's CRC,
 * written before the first home write of a replay) lets a replay that is itself cut skip the check the next time. Not
 * protected: a discarded group stays as its cut left it (a move cut between its two folder sectors leaves two names
 * on one chain), and a PC that writes over a torn sector first. A card re-formatted elsewhere is recognised by the
 * CRC of the volume's boot sector, which the header also carries.
 *
 * Pure C with device callbacks: the firmware binds it to the SD card (sdcard.c), the host tests to the RAM disk. All
 * calls under the SD lock (one caller at a time). */
#include <stdbool.h>
#include <stdint.h>

#define MJ_LBA  1024u   /* device sector of the header (card); the images follow it */
#define MJ_CAP  24u     /* sectors per group: 24 KiB of RAM (images and pre-images) */
#define MJ_SECTORS (2u * MJ_CAP + 2u)   /* the area: header, MJ_CAP images, MJ_CAP pre-images, the replay marker */

typedef struct {
    int (*read)(void *ctx, uint32_t lba, void *buf, uint32_t n);          /* device LBAs; 0 = ok */
    int (*write)(void *ctx, uint32_t lba, const void *buf, uint32_t n);
    int (*sync)(void *ctx);
    void *ctx;
    uint32_t base;      /* added to every home LBA (the volume's first sector on the device) */
    uint32_t jlba;      /* the journal header's device LBA */
} mj_dev_t;

void mj_attach(const mj_dev_t *d);      /* from now on writes go through the journal */
void mj_detach(void);                   /* commits nothing: call mj_flush first when the device is still there */
void mj_reset(void);                    /* power lost: the RAM group is gone (host tests: the next boot) */
bool mj_attached(void);
/* lba relative to the volume. 0 = ok, -1 = the device failed. Only while attached. */
int mj_read(uint32_t lba, void *buf, uint32_t n);
int mj_write(uint32_t lba, const void *buf, uint32_t n);
int mj_flush(void);                     /* commit the group (CTRL_SYNC, and before raw access by USB) */
/* At mount: commit a group left in RAM, then replay a journal left on the device. 1 = a group was replayed, 0 =
 * nothing to replay, 2 = a journal of another volume (the card was re-formatted elsewhere) was discarded, 3 = a
 * journal whose home sectors were changed elsewhere since the cut was discarded (the card is left as that computer
 * left it), -1 = the device failed. */
int mj_mount(void);
