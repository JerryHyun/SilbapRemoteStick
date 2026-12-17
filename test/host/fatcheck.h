#pragma once
/* fatcheck: a small, independent FAT12/16/32 structure checker (no FatFs code), standing in for `fsck.fat -n` in the
 * host tests so the card-format and power-cut checks run without external tools. It checks what a cross-link or a
 * broken format would show:
 *  - the boot sector (55AA, bytes/sector, cluster size, FAT type implied by the cluster count, FSINFO signatures);
 *  - every directory reachable from the root: entries, '.'/'..', and each file's and folder's cluster chain: every
 *    cluster in range, allocated, not bad, ending in end-of-chain, no loop, and NOT owned by another entry
 *    (cross-link), file chain length = ceil(size / cluster size);
 *  - FAT copies equal (reported separately: a cut between the two FAT writes leaves them different, which FatFs and
 *    the machine tolerate because they read the first copy only);
 *  - allocated clusters no entry owns ("lost": unused space, the result of a cut inside f_unlink; reported, not an
 *    error);
 *  - orphan long-name entries are counted, not an error (FAT drivers skip them). */
#include <stdbool.h>
#include <stdint.h>

typedef void (*fc_read_fn)(void *ctx, uint64_t lba, uint8_t out[512]);

typedef struct {
    int errors;               /* structural errors: anything here means the volume is damaged */
    int crosslinks;           /* clusters owned by two entries (also counted in errors) */
    int fat_copy_diff;        /* FAT sectors that differ between the copies */
    uint32_t lost;            /* allocated clusters nobody owns */
    uint32_t files, dirs;
    int fat_bits;             /* 12, 16, 32 */
    char first_error[160];
} fatcheck_t;

/* Checks the volume whose boot sector is at vol_lba. */
void fatcheck(fc_read_fn rd, void *ctx, uint64_t vol_lba, fatcheck_t *out);
