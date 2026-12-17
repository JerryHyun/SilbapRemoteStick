#pragma once
/* A sparse 512-byte-sector RAM disk behind ESP-IDF's FatFs on the host (drive 0), with a power-cut injector:
 * rd_cut_after(n) lets n more sector writes through, then the disk dies (the write that would be number n+1 and
 * every later read or write fail), which is what FatFs sees when the power goes. The image keeps exactly the sectors
 * written before the cut; rd_revive() + a fresh f_mount is the next boot. Unwritten sectors read as zeros. */
#include <stdbool.h>
#include <stdint.h>

typedef struct rd_img rd_img_t;

rd_img_t *rd_new(uint64_t sectors);
rd_img_t *rd_clone(const rd_img_t *src);
void      rd_free(rd_img_t *img);
void      rd_use(rd_img_t *img);              /* the image drive 0 works on from now on */
rd_img_t *rd_current(void);
void      rd_cut_after(long n);               /* -1: never */
void      rd_revive(void);                    /* power back: I/O works again, no cut armed */
long      rd_writes(void);                    /* sector writes since the last rd_reset_count() */
void      rd_reset_count(void);
bool      rd_dead(void);
/* The sector write the cut falls on is not lost but torn (review-3: the cut model's gap): RD_TEAR_HALF lands its
 * first 256 bytes and keeps the old rest, RD_TEAR_FF / RD_TEAR_00 leave the sector all 0xFF / all 0x00 (an erased or
 * zeroed page). RD_TEAR_NONE (default): the write is lost whole. Reset by rd_revive. */
enum { RD_TEAR_NONE, RD_TEAR_HALF, RD_TEAR_FF, RD_TEAR_00 };
void      rd_tear(int mode);
/* A transient write error: the n-th sector write from now fails (RES_ERROR), the disk stays alive; -1: never. */
void      rd_fail_once(long n);
/* Raw sector access for the checker (bypasses the cut injector). */
void      rd_read(const rd_img_t *img, uint64_t lba, uint8_t out[512]);
void      rd_write(rd_img_t *img, uint64_t lba, const uint8_t in[512]);
uint64_t  rd_sectors(const rd_img_t *img);
