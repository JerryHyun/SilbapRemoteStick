#include "store_fs.h"
#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <strings.h>
#include "fs_names.h"
#include "fcommit.h"
#include "fsio.h"
#include "fsops.h"
#include "webcore.h"

/* One listing at a time: the protocol task is the only caller (pc_handle runs on one task). */
static struct {
    const store_fs_cfg_t *cfg;
    DIR *d;
    char dir[PF_PATH_MAX + 64], abs[600];
    struct dirent *e;
} S;

struct pc_upload {
    fs_upload_t *u;
    uint8_t onc, reason;
    char dir[PF_PATH_MAX + 1], asked[PF_PATH_MAX + 1], name[PC_STORED_MAX + 1];   /* asked: as sent; name: on FAT */
};
static struct pc_upload s_up;                 /* one transfer at a time (one writer, 6.2) */

static uint8_t (*s_card_state)(void);
void store_fs_set_card_state(uint8_t (*card_state)(void)) { s_card_state = card_state; }

proto_result_t store_fs_result(int rc) {
    switch (rc) {
    case FS_OK:          return PR_OK;
    case FS_EEXIST:      return PR_EXISTS;
    case FS_ENOENT:      return PR_NOT_FOUND;
    case FS_ENOSPC:      return PR_NO_SPACE;
    case FS_EINVAL:      return PR_BAD_PATH;
    case FS_EINTO_SELF:  return PR_BAD_PATH;
    case FS_EBUSY_HOST:  return PR_BUSY_MACHINE;
    case FS_EBUSY:       return PR_BUSY_STICK;
    case FS_EBUSY_WRITER:return PR_BUSY_OTHER_DEVICE;
    case FS_EROFS:       return PR_READ_ONLY;
    case FS_EINUSE:      return PR_IN_USE;
    default: {                                /* the card itself failed: say what the app can do about it */
        uint8_t st = s_card_state ? s_card_state() : 0;
        return st >= 2 && st <= 6 ? PR_CARD_NEEDS_PREP : PR_CARD_ERROR;
    }
    }
}

static void lk(void) { if (S.cfg->lock) S.cfg->lock(); }
static void ul(void) { if (S.cfg->unlock) S.cfg->unlock(); }
static void absp(char *out, size_t sz, const char *rel) {
    snprintf(out, sz, "%s%s%s", S.cfg->root, rel[0] ? "/" : "", rel);
}

/* Checks a protocol path against the volume (review-2 I7): no segment may be a reserved commit name, and a segment
 * written as an 8.3 alias (FatFs makes "~1.HOO" for ".hooploop") must not resolve to a hidden folder or file (a leading-dot long name). */
static bool vol_path_ok(const char *path) {
    static char pre[PF_PATH_MAX + 1], name[PF_PATH_MAX + 1], real[260];   /* protocol task only: off its stack */
    size_t n = strlen(path);
    if (n > PF_PATH_MAX) return false;
    for (size_t i = 0, seg = 0; i <= n; i++) {
        if (path[i] != '/' && path[i]) continue;
        snprintf(name, sizeof name, "%.*s", (int)(i - seg), path + seg);
        if (fc_reserved_name(name)) return false;
        if (strchr(name, '~')) {
            snprintf(pre, sizeof pre, "%.*s", (int)i, path);
            lk();
            int rc = fsio_real_name(pre, real, sizeof real);
            ul();
            if (rc == FS_OK && (real[0] == '.' || fc_reserved_name(real))) return false;
        }
        seg = i + 1;
    }
    return true;
}

static proto_result_t dir_open(void *ctx, const char *path) {
    (void)ctx;
    if (!vol_path_ok(path)) return PR_BAD_PATH;
    if (S.d) { lk(); closedir(S.d); ul(); S.d = NULL; fs_inflight_leave(); }
    snprintf(S.dir, sizeof S.dir, "%s", path);
    absp(S.abs, sizeof S.abs, path);
    lk();
    S.d = opendir(S.abs);
    ul();
    /* The DIR lives across several lock holds: no coherency re-mount may invalidate it meanwhile, or the page
     * would end early and look complete (review I11). Left in dir_close. */
    if (S.d) fs_inflight_enter();
    return S.d ? PR_OK : PR_NOT_FOUND;
}

static bool dir_next(void *ctx, ls_entry_t *e) {
    (void)ctx;
    for (;;) {
        lk();
        S.e = S.d ? readdir(S.d) : NULL;
        ul();
        if (!S.e) return false;
        const char *n = S.e->d_name;
        if (n[0] == '.' || fs_hidden_name(n) || fc_reserved_name(n)) continue;   /* the stick's own and OS clutter (5.1) */
        int k = snprintf(S.abs, sizeof S.abs, "%s/%s%s%s", S.cfg->root, S.dir, S.dir[0] ? "/" : "", n);
        if (k < 0 || (size_t)k >= sizeof S.abs) continue;
        struct stat st;
        lk();
        int r = stat(S.abs, &st);
        ul();
        if (r != 0) continue;
        e->name = n;
        e->kind = S_ISDIR(st.st_mode) ? 1 : 0;
        e->size = e->kind ? 0 : (st.st_size > 0xFFFFFFFF ? 0xFFFFFFFFu : (uint32_t)st.st_size);
        return true;
    }
}

static void dir_close(void *ctx) {
    (void)ctx;
    if (S.d) { lk(); closedir(S.d); ul(); fs_inflight_leave(); }
    S.d = NULL;
}

static proto_result_t do_stat(void *ctx, const char *path, uint32_t *size, bool *is_dir) {
    (void)ctx;
    if (!vol_path_ok(path)) return PR_BAD_PATH;
    absp(S.abs, sizeof S.abs, path);
    struct stat st;
    lk();
    int r = stat(S.abs, &st);
    ul();
    if (r != 0) return PR_NOT_FOUND;
    *is_dir = S_ISDIR(st.st_mode);
    *size = *is_dir ? 0 : (uint32_t)st.st_size;
    return PR_OK;
}

static proto_result_t claim(void *ctx) { (void)ctx; return store_fs_result(fs_claim()); }
static void release(void *ctx) { (void)ctx; fs_release(); }
static proto_result_t do_remove(void *ctx, const char *path) {
    (void)ctx;
    return vol_path_ok(path) ? store_fs_result(fs_delete(path, NULL)) : PR_BAD_PATH;
}
static proto_result_t do_move(void *ctx, const char *from, const char *to) {
    (void)ctx;
    return vol_path_ok(from) && vol_path_ok(to) ? store_fs_result(fs_move(from, to)) : PR_BAD_PATH;
}

static void split(const char *path, char *dir, size_t dsz, char *name, size_t nsz) {
    const char *sl = strrchr(path, '/');
    if (!sl) { dir[0] = 0; snprintf(name, nsz, "%s", path); return; }
    snprintf(dir, dsz, "%.*s", (int)(sl - path), path);
    snprintf(name, nsz, "%s", sl + 1);
}

/* The machine's design folder (design.md 8): made on demand, inside the disk claim, when a send goes there and the
 * user (or a DELETE) removed it, or the card came with other files at the root (review I7). */
static bool is_embf(const char *dir) { return !strcasecmp(dir, "EMB/Embf"); }

static proto_result_t up_begin(void *ctx, const char *path, uint32_t size, uint8_t onc, pc_upload_t **out) {
    (void)ctx;
    if (s_up.u) return PR_BUSY_OTHER_DEVICE;
    if (!vol_path_ok(path)) return PR_BAD_PATH;
    split(path, s_up.dir, sizeof s_up.dir, s_up.asked, sizeof s_up.asked);
    /* The name as FAT will hold it (review I8): the EXISTS check, the stored name and the receipt all use it. */
    if (!wc_sd_safe_name(s_up.asked, s_up.name, sizeof s_up.name)) return PR_BAD_PATH;
    s_up.reason = strcmp(s_up.asked, s_up.name) ? PC_NAME_NOT_FAT : 0;
    static char mapped[PF_PATH_MAX + PC_STORED_MAX + 2];   /* protocol task only (one upload at a time) */
    snprintf(mapped, sizeof mapped, "%s%s%s", s_up.dir, s_up.dir[0] ? "/" : "", s_up.name);
    int rc = fs_claim();                              /* outer claim: the folder and the upload share one detach */
    if (rc != FS_OK) return store_fs_result(rc);
    if (onc == 0) {
        /* Fail if it exists, checked only now: the claim detached the host and re-mounted the volume, so a file the
         * machine saved a moment ago is seen (review-2 M3). Commit checks again (fs_upload_commit_new). */
        uint32_t sz; bool d;
        if (do_stat(NULL, mapped, &sz, &d) == PR_OK) { fs_release(); return PR_EXISTS; }
    }
    if (is_embf(s_up.dir)) {
        int m = fs_mkdir("EMB");
        if (m == FS_OK || m == FS_EEXIST) m = fs_mkdir(s_up.dir);
        (void)m;                                      /* a failure shows up as NOT_FOUND from the upload below */
    }
    rc = fs_upload_begin(s_up.dir, s_up.name, size, &s_up.u);
    fs_release();                                     /* the upload holds its own (nested) claim until it ends */
    if (rc != FS_OK) { s_up.u = NULL; return store_fs_result(rc); }
    s_up.onc = onc;
    *out = &s_up;
    return PR_OK;
}

static proto_result_t up_write(void *ctx, pc_upload_t *u, const uint8_t *data, uint32_t n) {
    (void)ctx;
    return store_fs_result(fs_upload_write(u->u, data, n));
}

static void crc_step(void *ctx, const uint8_t *p, size_t n) { *(uint32_t *)ctx = pf_crc32(*(uint32_t *)ctx, p, n); }

static proto_result_t up_commit(void *ctx, pc_upload_t *u, uint32_t size, uint32_t crc, pc_receipt_t *r) {
    (void)ctx;
    fs_upload_t *fu = u->u;
    u->u = NULL;
    /* Size and CRC of the bytes as the card stores them, before the file gets its name (review I1). */
    uint64_t got = 0;
    uint32_t c = 0;
    int rc = fs_upload_close(fu);
    if (rc == FS_OK) rc = fs_upload_read_back(fu, crc_step, &c, &got);
    if (rc != FS_OK) { fs_upload_abort(fu); return store_fs_result(rc); }
    if (got != size || c != crc) { fs_upload_abort(fu); return PR_CRC_MISMATCH; }
    char name[PC_STORED_MAX + 1];
    if (u->onc == 2) rc = fs_upload_commit(fu, 0, name, sizeof name);       /* "name (2).jef" on a conflict */
    else {
        /* 0: fail if it exists (checked again on the volume as it is now); 1: replace. */
        rc = u->onc == 0 ? fs_upload_commit_new(fu, 0) : fs_upload_commit_replace(fu, 0, NULL);
        snprintf(name, sizeof name, "%s", u->name);
    }
    if (rc != FS_OK) return store_fs_result(rc);
    snprintf(r->folder, sizeof r->folder, "%s", u->dir);
    snprintf(r->name, sizeof r->name, "%s", name);
    snprintf(r->original, sizeof r->original, "%s", u->asked);
    r->reason = (uint8_t)(u->reason | (strcmp(name, u->name) ? PC_NAME_CONFLICT : 0));
    return PR_OK;
}

static void up_abort(void *ctx, pc_upload_t *u) {
    (void)ctx;
    fs_upload_abort(u->u);
    u->u = NULL;
}

static uint32_t generation(void *ctx) { (void)ctx; return S.cfg->generation ? S.cfg->generation() : 0; }
static void space(void *ctx, uint64_t *t, uint64_t *f) {
    (void)ctx;
    *t = S.cfg->total_bytes ? S.cfg->total_bytes() : 0;
    *f = S.cfg->free_bytes ? S.cfg->free_bytes() : 0;
}

void store_fs_bind(pc_store_t *s, const store_fs_cfg_t *cfg) {
    S.cfg = cfg;
    S.d = NULL;
    memset(&s_up, 0, sizeof s_up);               /* a boot: no upload survives */
    s->ctx = NULL;
    s->dir_open = dir_open; s->dir_next = dir_next; s->dir_close = dir_close;
    s->stat = do_stat; s->claim = claim; s->release = release; s->remove = do_remove; s->move = do_move;
    s->up_begin = up_begin; s->up_write = up_write; s->up_commit = up_commit; s->up_abort = up_abort;
    s->generation = generation; s->space = space;
}
