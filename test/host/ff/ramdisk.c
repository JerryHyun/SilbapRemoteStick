#include <stdio.h>
/* See ramdisk.h. Also the few OS hooks ESP-IDF's FatFs needs on the host (memory, mutex, clock, VolToPart). */
#include "ramdisk.h"
#include <stdlib.h>
#include <string.h>
#include "ff.h"
#include "diskio.h"

typedef struct { uint64_t lba; uint8_t d[512]; } sec_t;
struct rd_img { uint64_t sectors; size_t n, cap; sec_t *s; size_t *h; size_t hcap; };   /* h: open-addressing index+1 */

static rd_img_t *s_img;
static long s_cut = -1, s_writes, s_fail = -1;
static bool s_dead;
static int s_tear;

static size_t slot(const rd_img_t *m, uint64_t lba) {
    size_t i = (size_t)((lba * 0x9E3779B97F4A7C15ull) >> 20) & (m->hcap - 1);
    while (m->h[i] && m->s[m->h[i] - 1].lba != lba) i = (i + 1) & (m->hcap - 1);
    return i;
}
static void rehash(rd_img_t *m) {
    free(m->h);
    m->h = calloc(m->hcap, sizeof *m->h);
    for (size_t k = 0; k < m->n; k++) m->h[slot(m, m->s[k].lba)] = k + 1;
}

rd_img_t *rd_new(uint64_t sectors) {
    rd_img_t *m = calloc(1, sizeof *m);
    m->sectors = sectors;
    m->hcap = 1024;
    m->h = calloc(m->hcap, sizeof *m->h);
    return m;
}
rd_img_t *rd_clone(const rd_img_t *src) {
    rd_img_t *m = calloc(1, sizeof *m);
    *m = *src;
    m->s = malloc((m->cap ? m->cap : 1) * sizeof *m->s);
    memcpy(m->s, src->s, src->n * sizeof *m->s);
    m->h = malloc(m->hcap * sizeof *m->h);
    memcpy(m->h, src->h, m->hcap * sizeof *m->h);
    return m;
}
void rd_free(rd_img_t *m) { if (m) { free(m->s); free(m->h); free(m); } }
void rd_use(rd_img_t *m) { s_img = m; }
rd_img_t *rd_current(void) { return s_img; }
void rd_cut_after(long n) { s_cut = n < 0 ? -1 : s_writes + n; }
void rd_revive(void) { s_dead = false; s_cut = -1; s_tear = RD_TEAR_NONE; s_fail = -1; }
void rd_tear(int mode) { s_tear = mode; }
void rd_fail_once(long n) { s_fail = n < 0 ? -1 : s_writes + n; }
long rd_writes(void) { return s_writes; }
void rd_reset_count(void) { s_writes = 0; }
bool rd_dead(void) { return s_dead; }
uint64_t rd_sectors(const rd_img_t *m) { return m->sectors; }

void rd_read(const rd_img_t *m, uint64_t lba, uint8_t out[512]) {
    size_t i = slot(m, lba);
    if (m->h[i]) memcpy(out, m->s[m->h[i] - 1].d, 512);
    else memset(out, 0, 512);
}
void rd_write(rd_img_t *m, uint64_t lba, const uint8_t in[512]) {
    size_t i = slot(m, lba);
    if (m->h[i]) { memcpy(m->s[m->h[i] - 1].d, in, 512); return; }
    if (m->n == m->cap) { m->cap = m->cap ? m->cap * 2 : 256; m->s = realloc(m->s, m->cap * sizeof *m->s); }
    m->s[m->n].lba = lba;
    memcpy(m->s[m->n].d, in, 512);
    m->h[i] = ++m->n;
    if (m->n * 2 > m->hcap) { m->hcap *= 2; rehash(m); }
}

/* ---- FatFs disk I/O (ffconf.h renames disk_* to ff_disk_*) ---- */
DSTATUS ff_disk_initialize(BYTE pdrv) { return pdrv == 0 && s_img ? 0 : STA_NOINIT; }
DSTATUS ff_disk_status(BYTE pdrv) { return pdrv == 0 && s_img ? 0 : STA_NOINIT; }
DRESULT ff_disk_read(BYTE pdrv, BYTE *buf, LBA_t sector, UINT count) {
    if (pdrv || !s_img || s_dead) return RES_ERROR;
    for (UINT i = 0; i < count; i++) {
        if (sector + i >= s_img->sectors) { if (getenv("FC_DEBUG")) fprintf(stderr, "rd: read past the end %llu\n", (unsigned long long)(sector + i)); return RES_PARERR; }
        rd_read(s_img, sector + i, buf + 512 * i);
    }
    return RES_OK;
}
DRESULT ff_disk_write(BYTE pdrv, const BYTE *buf, LBA_t sector, UINT count) {
    if (pdrv || !s_img || s_dead) { if (getenv("FC_DEBUG")) fprintf(stderr, "rd: write while dead\n"); return RES_ERROR; }
    for (UINT i = 0; i < count; i++) {                  /* sector by sector: a cut can fall inside a multi-sector write */
        if (sector + i >= s_img->sectors) { if (getenv("FC_DEBUG")) fprintf(stderr, "rd: write past the end %llu\n", (unsigned long long)(sector + i)); return RES_PARERR; }
        if (s_fail >= 0 && s_writes == s_fail) { s_fail = -1; s_writes++; return RES_ERROR; }   /* counted, not written */
        if (s_cut >= 0 && s_writes >= s_cut) {
            if (!s_dead && s_tear != RD_TEAR_NONE) {
                uint8_t t[512];
                rd_read(s_img, sector + i, t);
                if (s_tear == RD_TEAR_HALF) memcpy(t, buf + 512 * i, 256);
                else memset(t, s_tear == RD_TEAR_FF ? 0xFF : 0x00, 512);
                rd_write(s_img, sector + i, t);
            }
            s_dead = true;
            return RES_ERROR;
        }
        rd_write(s_img, sector + i, buf + 512 * i);
        s_writes++;
    }
    return RES_OK;
}
DRESULT ff_disk_ioctl(BYTE pdrv, BYTE cmd, void *buf) {
    if (pdrv || !s_img) return RES_ERROR;
    if (s_dead) return RES_ERROR;
    switch (cmd) {
    case CTRL_SYNC: case CTRL_TRIM: return RES_OK;
    case GET_SECTOR_COUNT: *(LBA_t *)buf = (LBA_t)s_img->sectors; return RES_OK;
    case GET_SECTOR_SIZE: *(WORD *)buf = 512; return RES_OK;
    case GET_BLOCK_SIZE: *(DWORD *)buf = 1; return RES_OK;
    default: return RES_PARERR;
    }
}

void *ff_memalloc(unsigned n) { return malloc(n); }
void ff_memfree(void *p) { free(p); }
int ff_mutex_create(int vol) { (void)vol; return 1; }
void ff_mutex_delete(int vol) { (void)vol; }
int ff_mutex_take(int vol) { (void)vol; return 1; }
void ff_mutex_give(int vol) { (void)vol; }
DWORD get_fattime(void) { return ((DWORD)(2026 - 1980) << 25) | (12u << 21) | (17u << 16); }
PARTITION VolToPart[FF_VOLUMES] = { {0, 0}, {1, 0} };
