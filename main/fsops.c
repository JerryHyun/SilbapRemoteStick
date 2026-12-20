/* fsops: every SD mutation from the web API and WebDAV. See fsops.h for the contract.
 * FatFs facts this relies on (ESP-IDF v5.5.2, components/fatfs):
 * - rename never replaces: f_rename returns FR_EXIST when the new name is taken by another object (src/ff.c
 *   f_rename), mapped to EEXIST by vfs/vfs_fat.c fresult_to_errno; so every target is probed with stat first,
 *   under the lock, and conflicts are resolved here;
 * - name lookups are case-insensitive, so stat("Rose.jef") finds "rose.jef". vfs_fat_stat leaves st_ino 0
 *   (update_stat_struct memsets the struct), so fs_rename lets fc_relink decide on FAT (a case-only change is one
 *   f_rename) and compares inodes on a POSIX host, where rename would replace the target;
 * - every change of a directory entry (mkdir, rename, move, remove) goes through fcommit's primitives (fc_mkdir,
 *   fc_relink, fc_remove), never through the POSIX calls, so the folder that gains an entry is given room first
 *   (review-3 M2);
 * - utime() is implemented (vfs/vfs_fat.c vfs_fat_utime -> f_utime: local time, 2 s steps, 1980 or later);
 * - readdir fills d_type (vfs_fat_readdir_r: DT_DIR / DT_REG); opendir takes no file slot (ff_memalloc), and an
 *   upload keeps exactly one fd open (max_files is 6). */
#include "fsops.h"
#include <dirent.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "diag.h"
#include "webcore.h"
#include "fcommit.h"
#include "fsio.h"
#ifdef ESP_PLATFORM
#include "esp_log.h"
#define LOGE_SETTLE() ESP_LOGE("fsops", "work files left on the card; recovery runs again at the next mount")
#else
#define LOGE_SETTLE() ((void)0)
#endif

#define FS_PATH_CAP 1024              /* root + '/' + rel (< WC_PATH_MAX) + '/' + name (<= 255) + " (999)" */
#define NAME_CAP    256
#define BATCH       16                /* directory entries read per lock section */

static char s_root[64];
static fs_hooks_t s_h;
static bool s_ready;
uint32_t fs_stat_probes;

/* Web mutations between their first and last step (see fsops.h). Only this file's task structure matters: every
 * increment has exactly one decrement on every exit path, so the count cannot drift. */
static uint32_t s_inflight;

void fs_inflight_enter(void) { s_inflight++; }
void fs_inflight_leave(void) { if (s_inflight) s_inflight--; }
uint32_t fs_inflight(void) { return s_inflight; }

static void lock(void)      { if (s_h.lock) s_h.lock(); }
static void unlock(void)    { if (s_h.unlock) s_h.unlock(); }
static void close_cat(void) { if (s_h.close_catalog_files) s_h.close_catalog_files(); }
static void changed(void)   { if (s_h.changed) s_h.changed(); }
/* Never under the lock: refresh only stamps a counter and may re-mount the volume when the bus goes quiet. */
static void activity(void)  { if (s_h.activity) s_h.activity(); }
static int64_t now_s(void)  { return s_h.now ? s_h.now() : (int64_t)time(NULL); }

/* The disk-ownership gate (fsops.h): never under the lock, before the first step of a mutation. */
static bool s_vol_ro;                                     /* the mount's write probe failed (I9) */
int fs_probe_writable(void) {
    if (!s_ready) return FS_EIO;
    lock();
    int rc = fc_probe_writable();
    unlock();
    s_vol_ro = rc != FS_OK;
    return rc;
}
int fs_claim(void) {
    if (!s_ready) return FS_EIO;
    if (s_vol_ro) return FS_EROFS;                        /* before the host is detached for nothing */
    int rc = s_h.claim ? s_h.claim() : FS_OK;
    if (rc) diag_note('C', rc);
    return rc;
}
/* Before the host may get the card back: no work file of the stick's may outlive the operation that made it (a step
 * that failed half-way), or the machine would see it and recovery would later act on a card it has changed (review-3 I4).
 * Nothing to do (no card access) in the normal case. */
void fs_release(void) {
    if (!s_ready) return;
    lock();
    if (fc_settle() != FS_OK) LOGE_SETTLE();
    unlock();
    if (s_h.release) s_h.release();
}

static int map_errno(int e) {
    switch (e) {
    case ENOENT: case ENOTDIR:      return FS_ENOENT;
    case EEXIST:                    return FS_EEXIST;
    case ENOSPC:                    return FS_ENOSPC;
    case EINVAL: case ENAMETOOLONG: return FS_EINVAL;
    case EACCES: case EPERM: case EROFS: return FS_EROFS;   /* FatFs: FR_DENIED / FR_WRITE_PROTECTED */
    default:                        return FS_EIO;
    }
}

void fs_init(const char *root, const char *stick_rel, const fs_hooks_t *h) {
    s_ready = root && stick_rel && h && strlen(root) < sizeof s_root;
    if (!s_ready) return;
    strcpy(s_root, root);
    fc_init(stick_rel);
    s_h = *h;
}

/* Scratch for one operation (heap: the HTTP task stacks are small). rel/dst have one spare byte for split(). */
typedef struct {
    char rel[WC_PATH_MAX + 1], dst[WC_PATH_MAX + 1];
    char name[NAME_CAP + 16];
    char a[FS_PATH_CAP], b[FS_PATH_CAP], t[FS_PATH_CAP];
} work_t;

/* One work area and one upload buffer, allocated once (BSS), not per call (review: a 16 KiB block per send on a heap
 * that NimBLE and the LCD have fragmented was refused, and the send died with CARD_ERROR). Safe because every caller
 * is a writer inside the disk claim (fs_claim: one writer at a time, web or app, nested steps of the same writer
 * included), and the flag below hands the area out once; a second taker, if one ever exists, falls back to the heap
 * as before and a failure there is noted (diag 'O') instead of being a bare FS_EIO. */
static work_t s_work;
static bool s_work_used;
/* The delete walk's name batch (4 KiB) is taken per recursion level: the top level uses the static one. */
static char s_nm[BATCH][NAME_CAP];
static bool s_nm_used;
static char (*nm_take(void))[NAME_CAP] {
    if (!__atomic_exchange_n(&s_nm_used, true, __ATOMIC_ACQ_REL)) return s_nm;
    char (*p)[NAME_CAP] = malloc(BATCH * NAME_CAP);
    if (!p) diag_oom(BATCH * NAME_CAP);
    return p;
}
static void nm_give(char (*p)[NAME_CAP]) {
    if (p == s_nm) __atomic_store_n(&s_nm_used, false, __ATOMIC_RELEASE);
    else free(p);
}
static work_t *work_take(void) {
    if (!__atomic_exchange_n(&s_work_used, true, __ATOMIC_ACQ_REL)) return &s_work;
    work_t *w = malloc(sizeof *w);
    if (!w) diag_oom(sizeof *w);
    return w;
}
static void work_give(work_t *w) {
    if (w == &s_work) __atomic_store_n(&s_work_used, false, __ATOMIC_RELEASE);
    else free(w);
}

/* out = root[/rel][/name]; false when it does not fit. */
static bool absp(char *out, const char *rel, const char *name) {
    int n = snprintf(out, FS_PATH_CAP, "%s%s%s%s%s", s_root, *rel ? "/" : "", rel, name ? "/" : "", name ? name : "");
    return n > 0 && n < FS_PATH_CAP;
}
/* Splits a normalised non-empty rel in place: returns the last segment; rel keeps the parent ("" = root). */
static const char *split(char *rel) {
    char *s = strrchr(rel, '/');
    if (!s) { memmove(rel + 1, rel, strlen(rel) + 1); rel[0] = 0; return rel + 1; }
    *s = 0;
    return s + 1;
}
static bool is_dir(const char *abs) { struct stat st; return stat(abs, &st) == 0 && S_ISDIR(st.st_mode); }

static int mkdir_impl(const char *rel) {
    if (!s_ready) return FS_EIO;
    fs_inflight_enter();
    work_t *w = work_take();
    if (!w) { fs_inflight_leave(); return FS_EIO; }
    int rc = FS_EINVAL;
    if (!wc_norm_path(rel, w->rel, sizeof w->rel - 1) || !w->rel[0]) goto out;
    const char *base = split(w->rel);
    if (!wc_sd_safe_name(base, w->name, sizeof w->name) || !absp(w->a, w->rel, w->name)) goto out;
    activity();                                          /* the machine and the web share the volume */
    lock();
    rc = fc_mkdir(w->rel, w->name);                      /* EEXIST (also a case variant on FAT), ENOENT without parent */
    unlock();
    if (rc == FS_OK) changed();                          /* the folder shows up on the disk; nothing served is touched */
out:
    fs_inflight_leave();
    work_give(w);
    return rc;
}

int fs_mkdir(const char *rel) {
    int rc = fs_claim();
    if (rc) { return rc; }
    rc = mkdir_impl(rel);
    fs_release();
    return rc;
}

static int rename_impl(const char *rel, const char *new_name) {
    if (!s_ready) return FS_EIO;
    fs_inflight_enter();
    work_t *w = work_take();
    if (!w) { fs_inflight_leave(); return FS_EIO; }
    int rc = FS_EINVAL;
    if (!wc_norm_path(rel, w->rel, sizeof w->rel - 1) || !w->rel[0]) goto out;
    if (!new_name || !wc_sd_safe_name(new_name, w->name, sizeof w->name)) goto out;
    if (!absp(w->a, w->rel, NULL)) goto out;
    const char *base = split(w->rel);
    bool same = !strcmp(base, w->name);
    if (!absp(w->b, w->rel, w->name)) goto out;
    activity();
    lock();
    struct stat sa, sb;
    if (stat(w->a, &sa)) rc = FS_ENOENT;
    else if (same) rc = FS_OK;                           /* nothing to do */
    else if (fc_path_in_use(w->a + strlen(s_root) + 1)) rc = FS_EINUSE;   /* the open send's folder (review-3 I5) */
    else if (stat(w->b, &sb) == 0 && sa.st_ino != 0 && (sa.st_ino != sb.st_ino || sa.st_dev != sb.st_dev))
        rc = FS_EEXIST;                                  /* POSIX host: another entry, which rename would replace */
    else { close_cat(); rc = fc_relink(w->rel, base, w->rel, w->name); }   /* one f_rename (fcommit.h) */
    unlock();
    if (rc == FS_OK && !same) changed();
out:
    fs_inflight_leave();
    work_give(w);
    return rc;
}

int fs_mkdir_at_mount(const char *rel) { return mkdir_impl(rel); }

int fs_rename(const char *rel, const char *new_name) {
    int rc = fs_claim();
    if (rc) { return rc; }
    rc = rename_impl(rel, new_name);
    fs_release();
    return rc;
}

static int move_impl(const char *rel, const char *dst_dir_rel) {
    if (!s_ready) return FS_EIO;
    fs_inflight_enter();
    work_t *w = work_take();
    if (!w) { fs_inflight_leave(); return FS_EIO; }
    int rc = FS_EINVAL;
    if (!wc_norm_path(rel, w->rel, sizeof w->rel - 1) || !w->rel[0]) goto out;
    if (!dst_dir_rel || !wc_norm_path(dst_dir_rel, w->dst, sizeof w->dst - 1)) goto out;
    size_t rl = strlen(w->rel);
    /* FAT names are case-insensitive: "d" and "D" are one folder (review-2 Minor) */
    if (!strcasecmp(w->dst, w->rel) || (!strncasecmp(w->dst, w->rel, rl) && w->dst[rl] == '/')) { rc = FS_EINTO_SELF; goto out; }
    if (!absp(w->a, w->rel, NULL) || !absp(w->t, w->dst, NULL)) goto out;
    const char *base = split(w->rel);
    bool same = !strcasecmp(w->rel, w->dst);             /* already in that folder */
    if (!absp(w->b, w->dst, base)) goto out;
    activity();
    lock();
    struct stat st;
    if (stat(w->a, &st) || !is_dir(w->t)) rc = FS_ENOENT;
    else if (same) rc = FS_OK;
    else if (fc_path_in_use(w->a + strlen(s_root) + 1)) rc = FS_EINUSE;   /* the open send's folder (review-3 I5) */
    else if (stat(w->b, &st) == 0) rc = FS_EEXIST;
    else { close_cat(); rc = fc_relink(w->rel, base, w->dst, base); }   /* destination given room first */
    unlock();
    if (rc == FS_OK && !same) changed();
out:
    fs_inflight_leave();
    work_give(w);
    return rc;
}

int fs_move(const char *rel, const char *dst_dir_rel) {
    int rc = fs_claim();
    if (rc) { return rc; }
    rc = move_impl(rel, dst_dir_rel);
    fs_release();
    return rc;
}

/* Deletes everything below p (an absolute folder path in a FS_PATH_CAP buffer) and p itself, bottom-up without
 * recursion: read up to BATCH names in one lock section, delete the files one lock section each (catalog files
 * closed every time: the USB side may have opened one in between), descend into the first subfolder, rmdir a
 * folder once it reads empty and climb back. Stops with FS_EIO when a pass makes no progress. */
static int rm_tree(char *p, size_t base_len, uint32_t *files, bool *any) {
    char (*nm)[NAME_CAP] = nm_take();
    if (!nm) return FS_EIO;
    unsigned char type[BATCH];
    int rc = FS_OK;
    bool denied = false;
    for (;;) {
        int n = 0;
        lock();
        DIR *d = opendir(p);
        if (!d) { rc = map_errno(errno); unlock(); break; }
        struct dirent *e;
        while (n < BATCH && (e = readdir(d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            if (fc_reserved_name(e->d_name)) continue;   /* the stick's work files: recovery's, never the app's */
            size_t l = strlen(e->d_name);
            if (l >= NAME_CAP) continue;
            memcpy(nm[n], e->d_name, l + 1);
            type[n++] = e->d_type;
        }
        closedir(d);
        unlock();
        size_t len = strlen(p);
        if (n == 0) {
            lock(); close_cat();
            int r = fc_remove(p + strlen(s_root) + 1);
            unlock();
            if (r) { rc = r; if (rc == FS_ENOENT || rc == FS_EEXIST) rc = FS_EIO; break; }
            *any = true;
            if (len <= base_len) break;
            *strrchr(p, '/') = 0;                        /* climb back to the parent */
            continue;
        }
        bool progress = false;
        int sub = -1;
        for (int i = 0; i < n; i++) {
            if (len + 1 + strlen(nm[i]) >= FS_PATH_CAP) continue;
            p[len] = '/'; strcpy(p + len + 1, nm[i]);
            bool dir = type[i] == DT_DIR;
            if (type[i] == DT_UNKNOWN) { lock(); dir = is_dir(p); unlock(); }
            if (dir) { if (sub < 0) sub = i; }
            else {
                lock(); close_cat();
                int r = fc_remove(p + strlen(s_root) + 1);
                unlock();
                if (!r) { (*files)++; progress = *any = true; }
                else if (r == FS_EROFS) denied = true;
            }
            p[len] = 0;
        }
        if (sub >= 0) { p[len] = '/'; strcpy(p + len + 1, nm[sub]); continue; }
        if (!progress) { rc = denied ? FS_EROFS : FS_EIO; break; }
    }
    nm_give(nm);
    return rc;
}

static int delete_impl(const char *rel, uint32_t *removed_files) {
    uint32_t files = 0;
    if (removed_files) *removed_files = 0;
    if (!s_ready) return FS_EIO;
    fs_inflight_enter();
    work_t *w = work_take();
    if (!w) { fs_inflight_leave(); return FS_EIO; }
    int rc = FS_EINVAL;
    bool any = false;
    if (!wc_norm_path(rel, w->rel, sizeof w->rel - 1) || !w->rel[0] || !absp(w->a, w->rel, NULL)) goto out;
    activity();
    lock();
    struct stat st;
    if (stat(w->a, &st)) { rc = FS_ENOENT; unlock(); goto out; }
    if (fc_path_in_use(w->rel)) { rc = FS_EINUSE; unlock(); goto out; }   /* the open send's folder (review-3 I5) */
    if (!S_ISDIR(st.st_mode)) {
        close_cat();
        rc = fc_remove(w->rel);
        unlock();
        if (rc == FS_OK) { files = 1; any = true; }
        goto out;
    }
    unlock();                                            /* a folder: one lock section per entry */
    rc = rm_tree(w->a, strlen(w->a), &files, &any);
out:
    if (any) changed();
    if (removed_files) *removed_files = files;
    fs_inflight_leave();
    work_give(w);
    return rc;
}

int fs_delete(const char *rel, uint32_t *removed_files) {
    int rc = fs_claim();
    if (rc) { if (removed_files) *removed_files = 0; return rc; }
    rc = delete_impl(rel, removed_files);
    fs_release();
    return rc;
}

/* ---- uploads: fsops buffers and holds the lock and the claim; fcommit.c does the file-system steps ---- */
struct fs_upload {
    fc_up_t *fc;
    int err;
    size_t n;                                            /* bytes waiting in buf */
    char dir[WC_PATH_MAX];
    char name[NAME_CAP];
    uint8_t buf[FS_CHUNK];
};
static fs_upload_t s_upload;                             /* the one upload in progress (fcommit allows one too) */
static bool s_upload_used;
static fs_upload_t *up_take(void) {
    if (!__atomic_exchange_n(&s_upload_used, true, __ATOMIC_ACQ_REL)) return &s_upload;
    fs_upload_t *u = malloc(sizeof *u);
    if (!u) diag_oom(sizeof *u);
    return u;
}
static void up_give(fs_upload_t *u) {
    if (u == &s_upload) __atomic_store_n(&s_upload_used, false, __ATOMIC_RELEASE);
    else free(u);
}

int fs_upload_begin(const char *dir_rel, const char *name, uint64_t size_hint, fs_upload_t **out) {
    if (!out) return FS_EINVAL;
    *out = NULL;
    if (!s_ready) return FS_EIO;
    int rc = fs_claim();                                  /* held until commit/abort: the host stays detached */
    if (rc) return rc;
    fs_inflight_enter();                                  /* the temp file stays open until commit/abort */
    fs_upload_t *u = up_take();
    work_t *w = work_take();
    rc = FS_EIO;
    if (!u || !w) goto fail;
    rc = FS_EINVAL;
    if (!dir_rel || !wc_norm_path(dir_rel, u->dir, sizeof u->dir)) goto fail;
    if (!name || !wc_sd_safe_name(name, u->name, sizeof u->name) || fc_reserved_name(u->name)) goto fail;
    wc_conflict_name(u->name, FS_MAX_CONFLICT, w->name, sizeof w->name);   /* the longest name commit may try */
    if (!absp(w->a, u->dir, w->name) || !absp(w->b, u->dir, NULL)) goto fail;
    u->fc = NULL; u->err = FS_OK; u->n = 0;
    activity();
    lock();
    uint64_t fr = s_h.free_bytes ? s_h.free_bytes() : UINT64_MAX;
    if (!is_dir(w->b)) rc = FS_ENOENT;
    else if (fr < FS_HEADROOM || size_hint > fr - FS_HEADROOM) rc = FS_ENOSPC;
    else rc = fc_begin(u->dir, w->name, &u->fc);   /* w->name: the longest name commit may try */
    unlock();
    if (rc) goto fail;
    work_give(w);
    *out = u;
    return FS_OK;
fail:
    diag_note('U', rc);
    fs_inflight_leave();
    up_give(u);
    work_give(w);
    fs_release();
    return rc;
}

/* Writes what is buffered (at most FS_CHUNK) to the temp file in one lock section. */
static int flush(fs_upload_t *u) {
    if (!u->n || u->err) return u->err;
    lock();
    u->err = fc_write(u->fc, u->buf, u->n);
    unlock();
    u->n = 0;
    return u->err;
}

int fs_upload_write(fs_upload_t *u, const void *data, size_t len) {
    if (!u) return FS_EINVAL;
    activity();                                          /* a long upload keeps the re-mount away */
    const uint8_t *p = data;
    while (len && !u->err) {
        size_t k = FS_CHUNK - u->n < len ? FS_CHUNK - u->n : len;
        memcpy(u->buf + u->n, p, k);
        u->n += k; p += k; len -= k;
        if (u->n == FS_CHUNK) flush(u);
    }
    return u->err;
}

#define PROBES_PER_HOLD 16
/* Under the lock: w->name / w->b = candidate k ("name", "name (k)"); FS_OK when free, FS_EEXIST when taken. */
static int cand(work_t *w, const fs_upload_t *u, unsigned k) {
    if (k == 1) strcpy(w->name, u->name);
    else wc_conflict_name(u->name, k, w->name, sizeof w->name);
    if (!absp(w->b, u->dir, w->name)) return FS_EINVAL;
    fs_stat_probes++;
    struct stat st;
    return stat(w->b, &st) == 0 ? FS_EEXIST : FS_OK;
}

static void upload_end(fs_upload_t *u) {
    up_give(u);
    fs_inflight_leave();                                 /* the matching enter was in fs_upload_begin */
    fs_release();                                        /* re-attaches the host (outermost claim) */
}

void fs_upload_abort(fs_upload_t *u) {
    if (!u) return;
    activity();
    lock();
    fc_abort(u->fc);
    unlock();
    upload_end(u);
}

/* Writes what is buffered and closes the temp file (f_close = f_sync: data, FAT and entry are on the card). */
int fs_upload_close(fs_upload_t *u) {
    if (!u) return FS_EINVAL;
    int rc = flush(u);
    lock();
    int r2 = fc_close(u->fc);
    unlock();
    if (rc == FS_OK) rc = r2;
    if (rc != FS_OK && u->err == FS_OK) u->err = rc;
    return rc;
}

int fs_upload_read_back(fs_upload_t *u, void (*fn)(void *ctx, const uint8_t *p, size_t n), void *ctx, uint64_t *size) {
    if (!u || u->err || u->n) return u && u->err ? u->err : FS_EINVAL;
    *size = 0;
    fsio_file_t *f = NULL;
    lock();
    int rc = fc_open_temp(u->fc, &f);
    unlock();
    if (rc) return rc;
    for (;;) {                                           /* u->buf is free: everything was flushed by the close */
        size_t got = 0;
        lock();
        rc = fsio_read(f, u->buf, FS_CHUNK, &got);
        unlock();
        if (rc || !got) break;
        fn(ctx, u->buf, got);
        *size += got;
    }
    lock();
    fsio_close(f);
    unlock();
    return rc;
}

/* One lock hold for the whole fcommit procedure: its renames must not interleave with anything
 * else on this volume (the host is detached; the lock keeps the stick's own readers out). */
static int commit_as(fs_upload_t *u, const char *name, bool replace, int64_t mtime, bool *replaced) {
    lock();
    close_cat();
    int rc = fc_commit(u->fc, name, replace, mtime, replaced);
    unlock();
    return rc;
}

int fs_upload_commit(fs_upload_t *u, int64_t mtime, char *final_name, size_t fn_sz) {
    if (!u) return FS_EINVAL;
    if (final_name && fn_sz) final_name[0] = 0;
    activity();
    work_t *w = work_take();
    int rc = w ? fs_upload_close(u) : FS_EIO;
    if (rc) goto fail;
    if (!mtime) mtime = now_s();
    /* First free "name (k)": probed PROBES_PER_HOLD names per lock hold (each stat is a linear FAT directory scan,
     * so a folder full of "(n)" siblings must not stall the lock), then fc_commit, which checks the name again on the
     * volume and refuses (FS_EEXIST, upload kept) if it is taken after all: the search then moves on. */
    rc = FS_EEXIST;
    for (unsigned k = 1; k <= FS_MAX_CONFLICT && rc == FS_EEXIST;) {
        lock();
        for (unsigned end = k + PROBES_PER_HOLD; k < end && k <= FS_MAX_CONFLICT; k++) {
            rc = cand(w, u, k);
            if (rc != FS_EEXIST) break;
        }
        unlock();
        if (rc != FS_OK) continue;                       /* EEXIST: next batch; EINVAL: loop ends */
        rc = commit_as(u, w->name, false, mtime, NULL);
        if (rc == FS_EEXIST) k++;
        else if (rc) goto consumed;
    }
    if (rc) goto fail;
    changed();
    if (final_name && fn_sz) snprintf(final_name, fn_sz, "%s", w->name);
    work_give(w);
    upload_end(u);
    return FS_OK;
fail:
    work_give(w);
    fs_upload_abort(u);                                  /* removes the temp file */
    return rc;
consumed:                                                /* fc_commit rolled back and ended the upload itself */
    work_give(w);
    upload_end(u);
    return rc;
}

static int commit_named(fs_upload_t *u, int64_t mtime, bool replace, bool *replaced) {
    if (replaced) *replaced = false;
    if (!u) return FS_EINVAL;
    activity();
    int rc = fs_upload_close(u);
    if (rc) { fs_upload_abort(u); return rc; }
    if (!mtime) mtime = now_s();
    rc = commit_as(u, u->name, replace, mtime, replaced);
    /* FS_EEXIST leaves the upload open (fc_commit's contract): fail-if-exists, or a folder has the name. */
    if (rc == FS_EEXIST) { fs_upload_abort(u); return rc; }
    if (rc == FS_OK) changed();
    upload_end(u);
    return rc;
}

int fs_upload_commit_replace(fs_upload_t *u, int64_t mtime, bool *replaced) { return commit_named(u, mtime, true, replaced); }
int fs_upload_commit_new(fs_upload_t *u, int64_t mtime) { return commit_named(u, mtime, false, NULL); }

int fs_recover(void) {
    if (!s_ready) return FS_EIO;
    lock();
    int rc = fc_recover();
    unlock();
    return rc;
}
