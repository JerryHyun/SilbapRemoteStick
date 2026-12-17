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

/* Stack: every call here runs under the SD lock, one at a time, and none of these functions calls itself or another
 * one that uses the same buffer, so their path and FILINFO buffers are static (review-3 M1: a 600-byte path and a
 * 300-byte FILINFO per frame made recovery overflow the 6 KiB protocol task). tools/stack_gate.py checks the depth. */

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
    static char p[P_CAP];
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
    static char p[P_CAP];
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
    static char p[P_CAP];
    static FILINFO fi;
    memset(st, 0, sizeof *st);
    if (!mk(p, path)) return FS_EINVAL;
    FRESULT r = f_stat(p, &fi);
    if (r != FR_OK) return map(r);
    st->is_dir = (fi.fattrib & AM_DIR) != 0;
    st->size = fi.fsize;
    st->read_only = (fi.fattrib & AM_RDO) != 0;
    st->hidden = (fi.fattrib & AM_HID) != 0;
    st->stamp = (uint32_t)fi.fdate << 16 | fi.ftime;
    if (st->is_dir) {                            /* the folder's own cluster: f_opendir has it */
        FF_DIR *d = malloc(sizeof *d);
        if (!d) return FS_EIO;
        r = f_opendir(d, p);
        if (r == FR_OK) { st->cluster = d->obj.sclust; f_closedir(d); }
        free(d);
        return map(r);
    }
    FIL *fp = malloc(sizeof *fp);                /* f_stat does not give the cluster: open it read-only */
    if (!fp) return FS_EIO;
    r = f_open(fp, p, FA_READ);
    if (r == FR_OK) { st->cluster = fp->obj.sclust; f_close(fp); }
    free(fp);
    return map(r);
}

int fsio_rename(const char *from, const char *to) {
    static char a[P_CAP], b[P_CAP];
    if (!mk(a, from) || !mk(b, to)) return FS_EINVAL;
    return map(f_rename(a, b));
}

int fsio_unlink(const char *path) {
    static char p[P_CAP];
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

int fsio_set_hidden(const char *path, bool hidden) {
    static char p[P_CAP];
    if (!mk(p, path)) return FS_EINVAL;
    return map(f_chmod(p, hidden ? AM_HID : 0, AM_HID));
}

int fsio_set_mtime(const char *path, int64_t t) {
    static char p[P_CAP];
    if (!mk(p, path)) return FS_EINVAL;
    time_t tt = (time_t)t;
    struct tm tm;
    if (!localtime_r(&tt, &tm) || tm.tm_year < 80) return FS_EINVAL;   /* FAT dates start in 1980 */
    static FILINFO fi;
    memset(&fi, 0, sizeof fi);
    fi.fdate = (WORD)(((tm.tm_year - 80) << 9) | ((tm.tm_mon + 1) << 5) | tm.tm_mday);
    fi.ftime = (WORD)((tm.tm_hour << 11) | (tm.tm_min << 5) | (tm.tm_sec / 2));
    return map(f_utime(p, &fi));
}

int fsio_mkdir(const char *path) {
    static char p[P_CAP];
    if (!mk(p, path)) return FS_EINVAL;
    return map(f_mkdir(p));
}

/* The entry's long name. Not from f_stat: when the path names an entry by its 8.3 alias, FatFs's f_stat answers the
 * name it was asked for (get_fileinfo copies the lookup buffer), so "~1.HOO" came back as "~1.HOO" and the check for
 * the stick's folder (store_fs.c vol_path_ok, review-2 I7) never saw ".hooploop". f_readdir fills both names from the
 * entry itself, so the folder is read and the entry matched by either name. */
int fsio_real_name(const char *path, char *out, size_t sz) {
    static char p[P_CAP], parent[P_CAP];
    if (!mk(p, path) || !sz) return FS_EINVAL;
    FILINFO *fi = malloc(sizeof *fi);
    if (!fi) return FS_EIO;
    FRESULT r = f_stat(p, fi);                               /* exists at all? (also refuses the root) */
    if (r == FR_OK) {
        char *slash = strrchr(p, '/');                       /* mk() always writes "<drive>/" */
        const char *leaf = slash + 1;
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
    static char p[P_CAP];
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
    static char p[P_CAP];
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


/* One FAT entry written in every FAT copy, the first copy first (FatFs and the machines read the first). */
static int set_fat(FATFS *fs, DWORD c, DWORD v, BYTE *buf) {
    size_t ss = SECTOR(fs);
    unsigned w = fs->fs_type == FS_FAT32 ? 4 : 2;
    size_t o = (size_t)((uint64_t)c * w % ss);
    for (BYTE i = 0; i < fs->n_fats; i++) {
        LBA_t sec = fs->fatbase + (LBA_t)fs->fsize * i + (LBA_t)((uint64_t)c * w / ss);
        if (disk_read(fs->pdrv, buf, sec, 1) != RES_OK) return FS_EIO;
        if (w == 4) {
            v = (v & 0x0FFFFFFF) | ((DWORD)buf[o + 3] & 0xF0) << 24;   /* the top 4 bits are reserved: kept */
            buf[o] = (BYTE)v; buf[o + 1] = (BYTE)(v >> 8); buf[o + 2] = (BYTE)(v >> 16); buf[o + 3] = (BYTE)(v >> 24);
        } else { buf[o] = (BYTE)v; buf[o + 1] = (BYTE)(v >> 8); }
        if (disk_write(fs->pdrv, buf, sec, 1) != RES_OK) return FS_EIO;
        if (fs->winsect == sec) fs->winsect = (LBA_t)0 - 1;
    }
    return FS_OK;
}

int fsio_dir_extend(const char *dir) {
    FATFS *fs; DWORD c;
    int rc = dir_head(dir, &fs, &c);
    if (rc) return rc;
    if (c == 0 || (fs->fs_type != FS_FAT16 && fs->fs_type != FS_FAT32)) return FS_ENOSPC;   /* a fixed root */
    size_t ss = SECTOR(fs);
    BYTE *buf = malloc(ss), *zero = calloc(1, ss);
    if (!buf || !zero) { free(buf); free(zero); return FS_EIO; }
    /* the folder's last cluster */
    DWORD last = c;
    for (uint32_t n = 0;; n++) {
        DWORD nx = next_clust(fs, last, buf);
        if (!nx || n > 65536) { rc = FS_EIO; goto out; }
        if (is_end(fs, nx)) break;
        last = nx;
    }
    /* a free cluster, from FatFs's own hint on (it is where FatFs would look) */
    DWORD f = 0, start = fs->last_clst >= 2 && fs->last_clst < fs->n_fatent ? fs->last_clst + 1 : 2;
    LBA_t cached = (LBA_t)0 - 1;
    unsigned w = fs->fs_type == FS_FAT32 ? 4 : 2;
    for (DWORD k = 0; k < fs->n_fatent - 2; k++) {
        DWORD x = start + k;
        if (x >= fs->n_fatent) x = x - fs->n_fatent + 2;
        LBA_t sec = fs->fatbase + (LBA_t)((uint64_t)x * w / ss);
        if (sec != cached) {
            if (disk_read(fs->pdrv, buf, sec, 1) != RES_OK) { rc = FS_EIO; goto out; }
            cached = sec;
        }
        size_t o = (size_t)((uint64_t)x * w % ss);
        DWORD v = w == 4 ? ((DWORD)buf[o] | (DWORD)buf[o + 1] << 8 | (DWORD)buf[o + 2] << 16 | (DWORD)buf[o + 3] << 24) & 0x0FFFFFFF
                         : (DWORD)buf[o] | (DWORD)buf[o + 1] << 8;
        if (v == 0) { f = x; break; }
    }
    if (!f) { rc = FS_ENOSPC; goto out; }
    /* 1. zero it: it is free, nobody reads it */
    LBA_t s0 = fs->database + (LBA_t)fs->csize * (f - 2);
    for (UINT k = 0; k < fs->csize; k++)
        if (disk_write(fs->pdrv, zero, s0 + k, 1) != RES_OK) { rc = FS_EIO; goto out; }
    if (disk_ioctl(fs->pdrv, CTRL_SYNC, NULL) != RES_OK) { rc = FS_EIO; goto out; }
    /* 2. end-of-chain on it (a cut after this: one lost cluster); 3. linked after the last one */
    if ((rc = set_fat(fs, f, w == 4 ? 0x0FFFFFFF : 0xFFFF, buf)) != FS_OK) goto out;
    if ((rc = set_fat(fs, last, f, buf)) != FS_OK) goto out;
    fs->winsect = (LBA_t)0 - 1;                  /* the window was clean (dir_head); FatFs re-reads what it needs */
    fs->last_clst = f;
    if (fs->free_clst >= 1 && fs->free_clst <= fs->n_fatent - 2) { fs->free_clst--; fs->fsi_flag |= 1; }
    if (disk_ioctl(fs->pdrv, CTRL_SYNC, NULL) != RES_OK) rc = FS_EIO;
out:
    free(buf); free(zero);
    return rc;
}

int fsio_set_dotdot(const char *dir, const char *parent) {
    FATFS *fs; DWORD d, pc;
    int rc = dir_head(dir, &fs, &d);
    if (rc) return rc;
    if (dir_head(parent, &fs, &pc) != FS_OK) return FS_ENOENT;
    if (fs->fs_type == FS_FAT32 && pc == (DWORD)fs->dirbase) pc = 0;   /* ".." of a folder in the root says 0 */
    if (d < 2 || d >= fs->n_fatent) return FS_EINVAL;
    size_t ss = SECTOR(fs);
    BYTE *buf = malloc(ss);
    if (!buf) return FS_EIO;
    LBA_t sec = fs->database + (LBA_t)fs->csize * (d - 2);
    if (disk_read(fs->pdrv, buf, sec, 1) != RES_OK) { free(buf); return FS_EIO; }
    BYTE *e = buf + DIR_SZ;                      /* "." then ".." */
    if (e[0] != '.' || e[1] != '.') { free(buf); return FS_EIO; }
    DWORD cur = (DWORD)e[26] | (DWORD)e[27] << 8 | (fs->fs_type == FS_FAT32 ? ((DWORD)e[20] | (DWORD)e[21] << 8) << 16 : 0);
    if (cur != pc) {
        e[26] = (BYTE)pc; e[27] = (BYTE)(pc >> 8);
        if (fs->fs_type == FS_FAT32) { e[20] = (BYTE)(pc >> 16); e[21] = (BYTE)(pc >> 24); }
        if (disk_write(fs->pdrv, buf, sec, 1) != RES_OK || disk_ioctl(fs->pdrv, CTRL_SYNC, NULL) != RES_OK) rc = FS_EIO;
        if (fs->winsect == sec) fs->winsect = (LBA_t)0 - 1;
    }
    free(buf);
    return rc;
}

/* The 8.3 name of a raw short entry as FatFs's get_fileinfo shows it (altname, or fname for an entry without a long
 * name): padding dropped, a '.' before a non-empty extension, OEM code page -> UTF-8. Single-byte code pages only (the
 * firmware uses 437); "" when a byte has no Unicode mapping. */
static void sfn_render(const BYTE *e, char *out, size_t cap) {
    size_t di = 0;
    for (int si = 0; si < 11; si++) {
        WCHAR wc = e[si];
        if (wc == ' ') continue;
        if (wc == 0x05) wc = DDEM;
        if (si == 8 && di + 1 < cap) out[di++] = '.';   /* as get_fileinfo: before a non-blank extension */
        if (wc >= 0x80) wc = ff_oem2uni(wc, FF_CODE_PAGE ? FF_CODE_PAGE : 437);
        if (!wc) { out[0] = 0; return; }
        char u[3]; size_t k = 0;
        if (wc < 0x80) u[k++] = (char)wc;
        else if (wc < 0x800) { u[k++] = (char)(0xC0 | wc >> 6); u[k++] = (char)(0x80 | (wc & 0x3F)); }
        else { u[k++] = (char)(0xE0 | wc >> 12); u[k++] = (char)(0x80 | ((wc >> 6) & 0x3F)); u[k++] = (char)(0x80 | (wc & 0x3F)); }
        if (di + k >= cap) { out[0] = 0; return; }
        memcpy(out + di, u, k); di += k;
    }
    out[di] = 0;
}

/* Where the short entry of `path` is: its sector and byte offset. Files: FatFs's own lookup (f_open keeps both).
 * Folders: f_stat gives the 8.3 name, which is unique in its folder, and the parent folder is read for it. */
static int locate(const char *path, FATFS **fsp, LBA_t *sect, size_t *off) {
    static char p[P_CAP], want[40], got[40];
    static FILINFO fi;
    if (!mk(p, path)) return FS_EINVAL;
    FRESULT r = f_stat(p, &fi);
    if (r != FR_OK) return map(r);
    if (!(fi.fattrib & AM_DIR)) {
        FIL *fp = malloc(sizeof *fp);
        if (!fp) return FS_EIO;
        r = f_open(fp, p, FA_READ);
        if (r != FR_OK) { free(fp); return map(r); }
        *fsp = fp->obj.fs;
        *sect = fp->dir_sect;
        *off = (size_t)(fp->dir_ptr - (*fsp)->win);
        f_close(fp);                             /* read-only: writes nothing, leaves the window as it is */
        free(fp);
        return FS_OK;
    }
    const char *w8 = fi.altname[0] ? fi.altname : fi.fname;         /* an 8.3 name: at most 12 characters */
    if (strlen(w8) >= sizeof want) return FS_EINVAL;
    memcpy(want, w8, strlen(w8) + 1);
    const char *slash = strrchr(path, '/');
    char *parent = p;                            /* reuse: the parent's volume-relative path */
    snprintf(parent, P_CAP, "%.*s", slash ? (int)(slash - path) : 0, path);
    FATFS *fs; DWORD c;
    int rc = dir_head(parent, &fs, &c);
    if (rc) return rc;
    size_t ss = SECTOR(fs);
    BYTE *buf = malloc(ss);
    if (!buf) return FS_EIO;
    rc = FS_ENOENT;
    LBA_t fixed = c == 0 ? fs->dirbase : 0;
    UINT fixed_n = c == 0 ? (UINT)((size_t)fs->n_rootdir * DIR_SZ / ss) : 0;
    for (uint32_t n = 0; rc == FS_ENOENT && n < 65536; n++) {
        UINT nsec = c ? fs->csize : fixed_n;
        LBA_t s0 = c ? fs->database + (LBA_t)fs->csize * (c - 2) : fixed;
        bool end = false;
        for (UINT k = 0; k < nsec && !end && rc == FS_ENOENT; k++) {
            if (disk_read(fs->pdrv, buf, s0 + k, 1) != RES_OK) { rc = FS_EIO; break; }
            for (size_t o = 0; o < ss; o += DIR_SZ) {
                BYTE *e = buf + o;
                if (e[0] == 0) { end = true; break; }
                if (e[0] == DDEM || e[0] == '.' || (e[11] & ATTR_LFN) == ATTR_LFN || (e[11] & 0x08)) continue;
                sfn_render(e, got, sizeof got);
                if (got[0] && !strcasecmp(got, want)) { *fsp = fs; *sect = s0 + k; *off = o; rc = FS_OK; break; }
            }
        }
        if (end || !c || rc != FS_ENOENT) break;
        c = next_clust(fs, c, buf);
        if (!c) { rc = FS_EIO; break; }
        if (is_end(fs, c)) break;
    }
    free(buf);
    return rc;
}

int fsio_forget(const char *path) {
    FATFS *fs; LBA_t sect; size_t off;
    int rc = locate(path, &fs, &sect, &off);
    if (rc) return rc;
    /* Every f_* call before this one ended in sync_fs/sync_window or wrote nothing, so the window is clean (every
     * caller syncs first: fcommit only calls this between whole f_* operations). A dirty window here would be a FAT or
     * directory sector FatFs still owes the card: refuse rather than guess. */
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
     * back and the cut fell between two sector writes; anywhere else they stay as orphaned parts, which FAT drivers
     * skip (their checksum matches no short entry). */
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
