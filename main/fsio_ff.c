/* fsio on FatFs (ESP-IDF v5.5 components/fatfs, R0.15 with ESP patches). Used by the firmware and, unchanged, by
 * the host power-cut test (test/host/test_fcommit.c), which compiles the same ff.c over a RAM disk. Every call runs
 * under sdcard_lock; FatFs's own volume mutex (FF_FS_REENTRANT) is taken inside each f_* call as usual.
 *
 * FatFs facts the commit procedure relies on (src/ff.c):
 * - f_close of a written file runs f_sync: the data sectors, the FAT and the directory entry (size, first cluster)
 *   reach the card, and sync_fs ends with CTRL_SYNC;
 * - f_rename registers the new entry first and removes the old one second (its own comment calls this "the critical
 *   section where an interruption can cause a cross-link"): a cut between the two sector writes leaves two entries
 *   pointing at one chain; f_rename never replaces (FR_EXIST);
 * - f_unlink removes the entry first and frees the chain second: a cut in between leaves lost clusters (unused space
 *   that chkdsk reclaims), never a live file on freed clusters;
 * - f_open keeps fp->dir_sect / fp->dir_ptr (the sector and the place in the window of the file's short entry) and
 *   fp->obj.sclust (its first cluster). fsio_forget uses those to drop one entry without touching the FAT. */
#include "fsio.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include "ff.h"
#include "diskio.h"
#include "fsops.h"

struct fsio_file { FIL f; };

static char s_drive[16] = "0:";

void fsio_set_root(const char *root) { snprintf(s_drive, sizeof s_drive, "%s", root ? root : ""); }

#define P_CAP 600
static bool mk(char *out, const char *path) {
    int n = snprintf(out, P_CAP, "%s/%s", s_drive, path ? path : "");
    return n > 0 && n < P_CAP;
}

static int map(FRESULT r) {
#ifndef ESP_PLATFORM
    if (r != FR_OK && r != FR_EXIST && r != FR_NO_FILE && r != FR_NO_PATH && getenv("FC_DEBUG"))
        fprintf(stderr, "fsio: FRESULT %d\n", (int)r);
#endif
    switch (r) {
    case FR_OK:                 return FS_OK;
    case FR_EXIST:              return FS_EEXIST;
    case FR_NO_FILE: case FR_NO_PATH: return FS_ENOENT;
    case FR_INVALID_NAME:       return FS_EINVAL;
    case FR_DENIED: case FR_WRITE_PROTECTED: return FS_EROFS;
    default:                    return FS_EIO;
    }
}

int fsio_create(const char *path, bool hidden, fsio_file_t **out) {
    char p[P_CAP];
    *out = NULL;
    if (!mk(p, path)) return FS_EINVAL;
    fsio_file_t *f = malloc(sizeof *f);
    if (!f) return FS_EIO;
    FRESULT r = f_open(&f->f, p, FA_CREATE_NEW | FA_WRITE);
    if (r == FR_OK && hidden) {
        /* The entry exists (empty) from here: hide it before any data goes in. f_chmod edits the entry in the
         * window; the f_close/f_sync that follows writes it. */
        r = f_chmod(p, AM_HID, AM_HID);
        if (r != FR_OK) { f_close(&f->f); f_unlink(p); }
    }
    if (r != FR_OK) { free(f); return map(r); }
    *out = f;
    return FS_OK;
}

int fsio_open_read(const char *path, fsio_file_t **out) {
    char p[P_CAP];
    *out = NULL;
    if (!mk(p, path)) return FS_EINVAL;
    fsio_file_t *f = malloc(sizeof *f);
    if (!f) return FS_EIO;
    FRESULT r = f_open(&f->f, p, FA_READ);
    if (r != FR_OK) { free(f); return map(r); }
    *out = f;
    return FS_OK;
}

int fsio_write(fsio_file_t *f, const void *p, size_t n) {
    UINT done = 0;
    FRESULT r = f_write(&f->f, p, (UINT)n, &done);
    if (r != FR_OK) return map(r);
    return done == n ? FS_OK : FS_ENOSPC;        /* FatFs reports a full volume as a short write */
}

int fsio_read(fsio_file_t *f, void *p, size_t n, size_t *got) {
    UINT k = 0;
    FRESULT r = f_read(&f->f, p, (UINT)n, &k);
    *got = k;
    return map(r);
}

int fsio_close(fsio_file_t *f) {
    if (!f) return FS_EINVAL;
    FRESULT r = f_close(&f->f);
    free(f);
    return map(r);
}

int fsio_stat(const char *path, fsio_stat_t *st) {
    char p[P_CAP];
    memset(st, 0, sizeof *st);
    if (!mk(p, path)) return FS_EINVAL;
    FILINFO fi;
    FRESULT r = f_stat(p, &fi);
    if (r != FR_OK) return map(r);
    st->is_dir = (fi.fattrib & AM_DIR) != 0;
    st->size = fi.fsize;
    st->read_only = (fi.fattrib & AM_RDO) != 0;
    if (st->is_dir) return FS_OK;
    FIL *fp = malloc(sizeof *fp);                /* f_stat does not give the cluster: open it read-only */
    if (!fp) return FS_EIO;
    r = f_open(fp, p, FA_READ);
    if (r == FR_OK) { st->cluster = fp->obj.sclust; f_close(fp); }
    free(fp);
    return map(r);
}

int fsio_rename(const char *from, const char *to) {
    char a[P_CAP], b[P_CAP];
    if (!mk(a, from) || !mk(b, to)) return FS_EINVAL;
    return map(f_rename(a, b));
}

int fsio_unlink(const char *path) {
    char p[P_CAP];
    if (!mk(p, path)) return FS_EINVAL;
    return map(f_unlink(p));
}

#if FF_MAX_SS != FF_MIN_SS
#define SECTOR(fs) ((size_t)(fs)->ssize)
#else
#define SECTOR(fs) ((size_t)FF_MAX_SS)
#endif
#define DIR_SZ   32
#define DDEM     0xE5                            /* deleted-entry mark */
#define ATTR_LFN 0x0F

int fsio_forget(const char *path) {
    char p[P_CAP];
    if (!mk(p, path)) return FS_EINVAL;
    FIL *fp = malloc(sizeof *fp);
    if (!fp) return FS_EIO;
    FRESULT r = f_open(fp, p, FA_READ);
    if (r != FR_OK) { free(fp); return map(r); }
    FATFS *fs = fp->obj.fs;
    LBA_t sect = fp->dir_sect;
    size_t off = (size_t)(fp->dir_ptr - fs->win);
    f_close(fp);                                 /* read-only: writes nothing, leaves the window as it is */
    free(fp);
    /* Every f_* call before this one ended in sync_fs/sync_window or wrote nothing, so the window is clean. A dirty
     * window here would be a FAT or directory sector FatFs still owes the card: refuse rather than guess. */
    if (fs->wflag || off % DIR_SZ || off + DIR_SZ > SECTOR(fs)) return FS_EIO;
    if (fs->winsect != sect) {
        if (disk_read(fs->pdrv, fs->win, sect, 1) != RES_OK) { fs->winsect = (LBA_t)0 - 1; return FS_EIO; }
        fs->winsect = sect;
    }
    BYTE *e = fs->win + off;
    if (e[0] == 0 || e[0] == DDEM || (e[11] & ATTR_LFN) == ATTR_LFN) return FS_EINVAL;
    /* Long-name parts precede their short entry and carry the checksum of its 8.3 name. The matching parts that sit
     * in this sector go with the short entry, in the same single sector write. Parts in the previous sector are not
     * touched: for a torn remnant (fcommit.c) they are already gone, because FatFs removes a long entry front to
     * back and the cut fell between two sector writes; anywhere else they would stay as orphaned parts, which FAT
     * drivers skip (fcommit only forgets reserved 8.3 names and such remnants). */
    BYTE sum = 0;
    for (int i = 0; i < 11; i++) sum = (BYTE)(((sum & 1) << 7) + (sum >> 1) + e[i]);
    size_t first = off;
    while (first >= DIR_SZ) {
        BYTE *q = fs->win + first - DIR_SZ;
        if (q[0] == DDEM || q[0] == 0 || (q[11] & ATTR_LFN) != ATTR_LFN || q[13] != sum) break;
        first -= DIR_SZ;
        if (q[0] & 0x40) break;                  /* the first part of the long name */
    }
    for (size_t k = first; k < off; k += DIR_SZ) fs->win[k] = DDEM;
    e[0] = DDEM;
    if (disk_write(fs->pdrv, fs->win, sect, 1) != RES_OK) { fs->winsect = (LBA_t)0 - 1; return FS_EIO; }
    if (disk_ioctl(fs->pdrv, CTRL_SYNC, NULL) != RES_OK) return FS_EIO;
    return FS_OK;
}

int fsio_set_hidden(const char *path, bool hidden) {
    char p[P_CAP];
    if (!mk(p, path)) return FS_EINVAL;
    return map(f_chmod(p, hidden ? AM_HID : 0, AM_HID));
}

int fsio_set_mtime(const char *path, int64_t t) {
    char p[P_CAP];
    if (!mk(p, path)) return FS_EINVAL;
    time_t tt = (time_t)t;
    struct tm tm;
    if (!localtime_r(&tt, &tm) || tm.tm_year < 80) return FS_EINVAL;   /* FAT dates start in 1980 */
    FILINFO fi;
    memset(&fi, 0, sizeof fi);
    fi.fdate = (WORD)(((tm.tm_year - 80) << 9) | ((tm.tm_mon + 1) << 5) | tm.tm_mday);
    fi.ftime = (WORD)((tm.tm_hour << 11) | (tm.tm_min << 5) | (tm.tm_sec / 2));
    return map(f_utime(p, &fi));
}

int fsio_mkdir(const char *path) {
    char p[P_CAP];
    if (!mk(p, path)) return FS_EINVAL;
    return map(f_mkdir(p));
}

/* The entry's long name. Not from f_stat: when the path names an entry by its 8.3 alias, FatFs's f_stat answers the
 * name it was asked for (get_fileinfo copies the lookup buffer), so "~1.HOO" came back as "~1.HOO" and the check for
 * the stick's folder (store_fs.c vol_path_ok, review-2 I7) never saw ".hooploop". f_readdir fills both names from the
 * entry itself, so the folder is read and the entry matched by either name. */
int fsio_real_name(const char *path, char *out, size_t sz) {
    char p[P_CAP];
    if (!mk(p, path) || !sz) return FS_EINVAL;
    FILINFO *fi = malloc(sizeof *fi);
    if (!fi) return FS_EIO;
    FRESULT r = f_stat(p, fi);                               /* exists at all? (also refuses the root) */
    if (r == FR_OK) {
        char *slash = strrchr(p, '/');                       /* mk() always writes "<drive>/" */
        const char *leaf = slash + 1;
        char parent[P_CAP];
        snprintf(parent, sizeof parent, "%.*s", (int)(slash - p), p);
        if (!strchr(parent, '/')) strcat(parent, "/");       /* "0:" -> "0:/", the root */
        FF_DIR *d = malloc(sizeof *d);
        bool found = false;
        r = d ? f_opendir(d, parent) : FR_NOT_ENOUGH_CORE;
        if (r == FR_OK) {
            while ((r = f_readdir(d, fi)) == FR_OK && fi->fname[0])
                if (!strcasecmp(fi->fname, leaf) || !strcasecmp(fi->altname, leaf)) { found = true; break; }
            f_closedir(d);
        }
        free(d);
        if (r == FR_OK && !found) r = FR_NO_FILE;
    }
    if (r == FR_OK) snprintf(out, sz, "%s", fi->fname);
    free(fi);
    return map(r);
}

int fsio_list(const char *dir, bool (*fn)(void *ctx, const char *name, uint64_t size), void *ctx) {
    char p[P_CAP];
    if (!mk(p, dir)) return FS_EINVAL;
    FF_DIR *d = malloc(sizeof *d);
    FILINFO *fi = malloc(sizeof *fi);
    FRESULT r = d && fi ? f_opendir(d, p) : FR_NOT_ENOUGH_CORE;
    if (r == FR_OK) {
        while ((r = f_readdir(d, fi)) == FR_OK && fi->fname[0])
            if (!(fi->fattrib & AM_DIR) && !fn(ctx, fi->fname, fi->fsize)) break;
        f_closedir(d);
    }
    free(d);
    free(fi);
    return map(r);
}

/* ---- raw folder access (FAT16/FAT32; FAT12 is refused by card preparation and treated as fixed here) ---- */
static int dir_head(const char *dir, FATFS **fsp, DWORD *sclust) {
    char p[P_CAP];
    if (!mk(p, dir)) return FS_EINVAL;
    FF_DIR *d = malloc(sizeof *d);
    if (!d) return FS_EIO;
    FRESULT r = f_opendir(d, p);
    if (r == FR_OK) { *fsp = d->obj.fs; *sclust = d->obj.sclust; f_closedir(d); }
    free(d);
    if (r != FR_OK) return map(r);
    FATFS *fs = *fsp;
    if (*sclust == 0 && fs->fs_type == FS_FAT32) *sclust = (DWORD)fs->dirbase;   /* the FAT32 root */
    if (fs->wflag) {                              /* see fsio_forget: FatFs owes the card nothing here */
#ifndef ESP_PLATFORM
        if (getenv("FC_DEBUG")) fprintf(stderr, "dir_head: window dirty\n");
#endif
        return FS_EIO;
    }
    return FS_OK;
}

/* Next cluster from the FAT on the card (FAT16/32), 0 on an error. */
static DWORD next_clust(FATFS *fs, DWORD c, BYTE *buf) {
    size_t ss = SECTOR(fs);
    if (fs->fs_type == FS_FAT32) {
        LBA_t sec = fs->fatbase + (LBA_t)(c * 4 / ss);
        if (disk_read(fs->pdrv, buf, sec, 1) != RES_OK) return 0;
        size_t o = c * 4 % ss;
        return ((DWORD)buf[o] | (DWORD)buf[o + 1] << 8 | (DWORD)buf[o + 2] << 16 | (DWORD)buf[o + 3] << 24) & 0x0FFFFFFF;
    }
    if (fs->fs_type == FS_FAT16) {
        LBA_t sec = fs->fatbase + (LBA_t)(c * 2 / ss);
        if (disk_read(fs->pdrv, buf, sec, 1) != RES_OK) return 0;
        size_t o = c * 2 % ss;
        return (DWORD)buf[o] | (DWORD)buf[o + 1] << 8;
    }
    return 0;
}
static bool is_end(FATFS *fs, DWORD c) { return c < 2 || c >= fs->n_fatent; }

int fsio_dir_layout(const char *dir, uint32_t *nclus, uint8_t **slots, size_t *nslots) {
    *nclus = 0; *slots = NULL; *nslots = 0;
    FATFS *fs; DWORD c;
    int rc = dir_head(dir, &fs, &c);
    if (rc) return rc;
    if (c == 0 || (fs->fs_type != FS_FAT16 && fs->fs_type != FS_FAT32)) return FS_OK;   /* fixed root */
    size_t ss = SECTOR(fs), per = (size_t)fs->csize * ss / DIR_SZ, cap = 0;
    BYTE *buf = malloc(ss);
    if (!buf) return FS_EIO;
    uint8_t *m = NULL;
    for (uint32_t n = 0; !is_end(fs, c) && n < 65536; n++) {
        if (*nslots + per > cap) {
            cap = cap ? cap * 2 : per * 4;
            uint8_t *mm = realloc(m, cap);
            if (!mm) { rc = FS_EIO; break; }
            m = mm;
        }
        LBA_t s0 = fs->database + (LBA_t)fs->csize * (c - 2);
        for (UINT k = 0; k < fs->csize && !rc; k++) {
            if (disk_read(fs->pdrv, buf, s0 + k, 1) != RES_OK) { rc = FS_EIO; break; }
            for (size_t o = 0; o < ss; o += DIR_SZ) m[(*nslots)++] = buf[o] != 0 && buf[o] != DDEM;
        }
        if (rc) break;
        (*nclus)++;
        c = next_clust(fs, c, buf);
        if (!c) { rc = FS_EIO; break; }
    }
    free(buf);
#ifndef ESP_PLATFORM
    if (rc && getenv("FC_DEBUG")) fprintf(stderr, "layout: rc %d at cluster %lu after %u\n", rc, (unsigned long)c, (unsigned)*nclus);
#endif
    if (rc) { free(m); *nslots = 0; *nclus = 0; return rc; }
    *slots = m;
    return FS_OK;
}

int fsio_dir_clusters(const char *dir, uint32_t *nclus) {
    *nclus = 0;
    FATFS *fs; DWORD c;
    int rc = dir_head(dir, &fs, &c);
    if (rc) return rc;
    if (c == 0 || (fs->fs_type != FS_FAT16 && fs->fs_type != FS_FAT32)) return FS_OK;
    BYTE *buf = malloc(SECTOR(fs));
    if (!buf) return FS_EIO;
    for (uint32_t n = 0; !is_end(fs, c) && n < 65536; n++) {
        (*nclus)++;
        c = next_clust(fs, c, buf);
        if (!c) { rc = FS_EIO; break; }
    }
    free(buf);
    return rc;
}

int fsio_dir_zero_after(const char *dir, uint32_t keep) {
    FATFS *fs; DWORD c;
    int rc = dir_head(dir, &fs, &c);
    if (rc) return rc;
    if (c == 0 || (fs->fs_type != FS_FAT16 && fs->fs_type != FS_FAT32)) return FS_OK;
    size_t ss = SECTOR(fs);
    BYTE *buf = malloc(ss), *zero = calloc(1, ss);
    if (!buf || !zero) { free(buf); free(zero); return FS_EIO; }
    for (uint32_t n = 0; !is_end(fs, c) && n < 65536 && !rc; n++) {
        if (n >= keep) {
            /* The first sector first: its 0x00 slot ends the folder for every FAT driver at once, so a cut later in
             * this loop already hides the rest. */
            LBA_t s0 = fs->database + (LBA_t)fs->csize * (c - 2);
            for (UINT k = 0; k < fs->csize; k++)
                if (disk_write(fs->pdrv, zero, s0 + k, 1) != RES_OK) { rc = FS_EIO; break; }
            if (fs->winsect >= s0 && fs->winsect < s0 + fs->csize) fs->winsect = (LBA_t)0 - 1;   /* stale window */
        }
        DWORD nx = next_clust(fs, c, buf);
        if (!nx) { rc = FS_EIO; break; }
        c = nx;
    }
    if (!rc && disk_ioctl(fs->pdrv, CTRL_SYNC, NULL) != RES_OK) rc = FS_EIO;
    free(buf); free(zero);
    return rc;
}
