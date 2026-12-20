#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "partition_card.h"
esp_err_t sdcard_mount(void);   /* bus width and clock from Kconfig (4-bit, 20 MHz unless set); finds the 16 GiB
                                 * SILBAPSTICK partition (LBA 2048, type 0x0C) and mounts it read-write at SD_MOUNT,
                                 * max_files 8, via a diskio window offset by first_lba. Never formats: a card
                                 * without that layout is refused with an error and nothing is mounted. */
void      sdcard_unmount(void);
#include "sdmmc_cmd.h"
/* Raw card access with nothing mounted (classify). ESP_ERR_INVALID_STATE while a card is mounted: never unmounts. */
esp_err_t sdcard_raw(esp_err_t (*fn)(sdmmc_card_t *card, void *ctx), void *ctx);
/* Runs fn on the card the stick has mounted, under the SD lock, without touching the mount (the refresh task's own
 * classification of a card whose volume went bad). ESP_ERR_INVALID_STATE when no card is mounted. */
esp_err_t sdcard_with_card(esp_err_t (*fn)(sdmmc_card_t *card, void *ctx), void *ctx);
/* Card preparation only, inside an exclusive section: unmounts a mounted card first. The caller mounts again. */
/* The mounted volume's data area: first data LBA (volume-relative) and sectors per cluster (READ_TEST). */
esp_err_t sdcard_data_area(uint32_t *data_lba, uint32_t *spc);
esp_err_t sdcard_raw_prepare(esp_err_t (*fn)(sdmmc_card_t *card, void *ctx), void *ctx);
/* Drops FatFs's cached FAT and directory sectors by detaching and mounting the same FATFS object again.
 * The machine writes the volume as raw sectors over USB MSC, behind FatFs's back, so without this the web's
 * listing is stale after the machine saves, and the machine's cached directory is stale after an upload.
 * Takes sdcard_lock; ESP_ERR_INVALID_STATE when nothing is mounted. Never unmounts for good: if the second
 * f_mount fails it retries once (ESP_FAIL when both fail: the drive is then registered with fs_type == 0).
 * f_mount(NULL) flushes nothing (this FatFs has FF_FS_LOCK = 0: it checks no open object and writes no dirty
 * window), so it invalidates every open FIL/FF_DIR and can lose a dirty FAT sector: the caller must not call
 * this while a web operation holds the volume open. That guard lives in refresh.c, next to fsops' in-flight
 * counter; sdcard.c must not depend on fsops. */
esp_err_t sdcard_remount(void);
bool      sdcard_present(void); /* mounted and sdmmc_get_status() (CMD13) == ESP_OK; takes sdcard_lock */
/* The partition the host is served (the same window /sd is mounted through). NULL when nothing is mounted; valid
 * until the next sdcard_unmount(). */
const card_vol_t *sdcard_volume(void);
#include "sdmmc_cmd.h"
sdmmc_card_t *sdcard_card(void); /* NULL without a card */
/* Sector moves on the mounted volume (the card window), lba relative to it; caller holds sdcard_lock. */
esp_err_t sdcard_read(void *buf, uint32_t lba, uint32_t n);
esp_err_t sdcard_write(const void *buf, uint32_t lba, uint32_t n);
void      sdcard_bench(void);   /* dev build: starts a task that benchmarks raw reads 10 s later (aligned DMA vs unaligned buffer) */
/* Identity of the card the volume is currently mounted for, to notice a swap inside one poll interval.
 * This is the FAT volume serial from the boot sector, not the CID: sdmmc_card_init() fills card->cid once and
 * nothing refreshes it afterwards (sdmmc_get_status() is CMD13 and only returns card status), so a CID compare
 * would never fire. Re-reading the boot sector costs one 512-byte read and is taken under sdcard_lock by the
 * caller. 0 when nothing is mounted or the sector cannot be read. */
uint32_t  sdcard_volume_serial(void);
/* The free space FatFs already knows (FSINFO or its last count), without a FAT scan: false when it does not know
 * it (a re-mount found FSINFO invalid). Takes sdcard_lock. Review-3 I8. */
bool      sdcard_free_known(uint64_t *bytes);
bool      sdcard_free_try(uint64_t *bytes);     /* the same, false at once when the SD lock is busy (the LCD) */
const char *sdcard_ff_drive(void); /* FatFs drive SD_MOUNT is mounted from ("0:"), for anything that needs the volume */
void      sdcard_lock(void);    /* recursive mutex around every SD access */
void      sdcard_unlock(void);
/* Lock rule: every SD/VFS access takes sdcard_lock (recursive): mount/unmount/remount, the CMD13 status poll,
 * every fsops step, the refresh task's counting walk, the web's directory scans and the WebDAV file stream (one
 * short hold per readdir/stat/read chunk, never across a network send or receive). The dongle keeps no logs on
 * the card (events go to the console only), so nothing else writes the volume. TinyUSB callbacks check the MSC state before taking the lock
 * (and the diskio window again after), so a BUSY disk never makes USB wait on a long operation. */
