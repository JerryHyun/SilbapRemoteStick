/* The file commit, the directory changes (move, rename, mkdir, remove) and their recovery. See fcommit.h and
 * docs/app-link/design.md "Storage" for the procedure and the cut-point table; test/host/test_fcommit.c,
 * test_dirops.c, test_review3.c and test_review4.c cut the power at every sector write (and inside the recovery) on
 * the real FatFs under the metadata journal and run fc_recover afterwards.
 *
 * Why this is enough: under the metadata journal (mjournal.h) every FatFs call that changes at most MJ_CAP metadata
 * sectors is all-or-nothing, so one f_rename (also a folder's ".." and a case-only change) lands whole or not at
 * all. What a cut can leave is then only a work file under a reserved name, and its name says what to do.
 *
 * Stack (review-3 M1): everything here runs under the SD lock, one call at a time, and no function in this file
 * calls itself or shares a buffer with a function it calls, so paths live in static storage, one set per function.
 * tools/stack_gate.py checks the resulting depth against each task's stack on the real Xtensa build. */
#include "fcommit.h"
#include "diag.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "fsops.h"
#ifdef ESP_PLATFORM
#include "esp_log.h"
#include "esp_random.h"
#define LOGW(...) ESP_LOGW("fcommit", __VA_ARGS__)
#else
#include <time.h>
#include <unistd.h>
#define LOGW(...) do { if (getenv("FC_DEBUG")) { fprintf(stderr, "fcommit: " __VA_ARGS__); fputc('\n', stderr); } } while (0)
#endif

#define PATH_CAP 600
#define DIR_CAP  320
#define NAME_CAP 260
#define LFN_MAX  255                             /* FAT long names: UTF-16 units */

struct fc_up {
    fsio_file_t *f;
    uint32_t id;
    uint32_t epoch;                              /* s_epoch at begin: a recovery since then removed its temp */
    char dir[DIR_CAP];
};

static char s_stick[64] = ".hooploop";
static fc_up_t *s_open;                          /* the one upload in progress */
static fc_up_t s_up_store;                       /* its storage, allocated once: no heap block per send */
static bool s_up_used;
static uint32_t s_epoch;
static bool s_left;                              /* a work file may be on the card (a cut, or a step that failed) */

void fc_init(const char *stick_dir) {
    if (stick_dir) snprintf(s_stick, sizeof s_stick, "%s", stick_dir);
    s_left = true;                               /* a volume we have not looked at yet */
}

static uint32_t new_id(void) {
#ifdef ESP_PLATFORM
    return esp_random() & 0xFFFFF;
#else
    static uint32_t seq;
    uint32_t x = (uint32_t)time(NULL) ^ (++seq * 2654435761u) ^ (uint32_t)getpid();
    x ^= x >> 15; x *= 0x2c1b3c6dU; x ^= x >> 12;
    return x & 0xFFFFF;
#endif
}

static bool join(char *out, const char *dir, const char *name) {
    int n = snprintf(out, PATH_CAP, "%s%s%s", dir, *dir ? "/" : "", name);
    return n > 0 && n < PATH_CAP;
}
/* A folder that exists ("" is the root, which FatFs's f_stat does not answer for). */
static bool is_folder(const char *dir) {
    fsio_stat_t st;
    return !*dir || (fsio_stat(dir, &st) == FS_OK && st.is_dir);
}
static int depth_of(const char *dir) {
    int d = *dir ? 1 : 0;
    for (const char *p = dir; *p; p++) d += *p == '/';
    return d;
}

/* ---- work names ----
 * The temp of a send:      ~HLxxxxx.NEW         (8.3, hidden; xxxxx = 5 hex digits of the send's id)
 * The old file parked by a replace:  ~HLxxxxx~NAME  (NAME = the name it is parked from and goes back to)
 * Both live in the send's folder. FAT looks names up case-insensitively and drops trailing dots and spaces, so the
 * test is made on the name as FAT would store it, in any case (review-3 I6). */
static bool id_prefix(const char *b, size_t n) {
    if (n < 9 || strncasecmp(b, FC_TEMP_PREFIX, 3)) return false;
    for (int i = 3; i < 8; i++) if (!isxdigit((unsigned char)b[i])) return false;
    return true;
}
static bool is_temp(const char *b, size_t n) { return n == 12 && id_prefix(b, n) && !strncasecmp(b + 8, ".NEW", 4); }
static bool is_parked(const char *b, size_t n) { return n > 9 && id_prefix(b, n) && b[8] == '~'; }
bool fc_reserved_name(const char *name) {
    if (!name) return false;
    size_t n = strlen(name);
    while (n && (name[n - 1] == '.' || name[n - 1] == ' ')) n--;
    return is_temp(name, n) || is_parked(name, n);
}
static void temp_name(char *out, const char *dir, uint32_t id) {
    char n[16];
    snprintf(n, sizeof n, FC_TEMP_PREFIX "%05lX.NEW", (unsigned long)(id & 0xFFFFF));
    join(out, dir, n);
}
static bool parked_name(char *out, const char *dir, uint32_t id, const char *name) {
    char n[NAME_CAP + 12];
    int k = snprintf(n, sizeof n, FC_TEMP_PREFIX "%05lX~%s", (unsigned long)(id & 0xFFFFF), name);
    return k > 0 && (size_t)k < sizeof n && join(out, dir, n);
}

/* ---- room: no folder grows while an entry is being added ----
 * FatFs grows a folder by linking a new cluster into its chain (FAT written) and only then zeroing it (ff.c dir_next
 * -> create_chain -> dir_clear); the journal commits the link before the zeroing (a multi-sector write flushes the
 * group first). A cut between the two leaves the folder with a cluster of old bytes, which every FAT driver reads as
 * entries: garbage files pointing at other files' clusters (review-3 P3). So before ANY operation adds an entry to a
 * folder, the folder must already have room for every entry the operation and its recovery may add, first-fit as
 * FatFs allocates. When it has not, the folder is grown by fsio_dir_extend, which zeroes a free cluster BEFORE it
 * links it: a cut at any sector leaves either the old folder or a longer one whose new cluster reads as free slots. */
static size_t u16_units(const char *name) {
    size_t u16 = 0;                              /* UTF-16 units of the UTF-8 name (4-byte sequences are 2 units) */
    for (const unsigned char *q = (const unsigned char *)name; *q; q++) {
        if ((*q & 0xC0) != 0x80) u16++;
        if (*q >= 0xF0) u16++;
    }
    return u16;
}
static size_t name_slots(const char *name) { return 1 + (u16_units(name) + 12) / 13; }   /* short entry + LFN parts */
static bool fits(const uint8_t *slots, size_t n, const size_t need[], int k) {
    uint8_t *m = malloc(n ? n : 1);
    if (!m) return false;
    memcpy(m, slots, n);
    bool ok = true;
    for (int i = 0; i < k && ok; i++) {          /* first fit, as dir_alloc does; nothing is freed in between */
        size_t run = 0, at = 0;
        ok = false;
        for (size_t j = 0; j < n; j++) {
            if (m[j]) { run = 0; continue; }
            if (!run) at = j;
            if (++run == need[i]) { memset(m + at, 1, need[i]); ok = true; break; }
        }
    }
    free(m);
    return ok;
}
#define MAX_GROWS 8
/* need[k]: the entries (in slots) the folder must be able to take, in the order they are added. */
static int make_room(const char *dir, const size_t need[], int k) {
    for (int round = 0; round <= MAX_GROWS; round++) {
        uint8_t *slots; size_t n; uint32_t nclus;
        int rc = fsio_dir_layout(dir, &nclus, &slots, &n);
        if (rc) return rc;
        bool ok = nclus == 0 || fits(slots, n, need, k);   /* a fixed root cannot grow: FatFs refuses, links nothing */
        free(slots);
        if (ok) return FS_OK;
        if (round == MAX_GROWS) break;
        if ((rc = fsio_dir_extend(dir)) != FS_OK) { LOGW("make_room %s: extend %d", dir, rc); return rc; }
    }
    return FS_EIO;
}

/* The stick's folder, made like any folder (its parent is given room first). */
static int stick_dir(void) {
    fsio_stat_t st;
    if (fsio_stat(s_stick, &st) == FS_OK) return FS_OK;
    size_t need[] = { 2 };                       /* ".hooploop": its long name and its short entry */
    int rc = make_room("", need, 1);
    if (!rc) rc = fsio_mkdir(s_stick);
    if (!rc) (void)fsio_set_hidden(s_stick, true);   /* hidden from the first mount on */
    return rc == FS_EEXIST ? FS_OK : rc;
}

int fc_probe_writable(void) {
    static char p[PATH_CAP];
    static const size_t one[] = { 1 };
    if (!join(p, s_stick, "WPROBE.JNL")) return FS_EINVAL;
    (void)fsio_unlink(p);                        /* a cut between create and unlink leaves it: harmless */
    int rc = stick_dir();
    if (!rc) rc = make_room(s_stick, one, 1);
    fsio_file_t *f;
    if (!rc) rc = fsio_create(p, true, &f);
    if (rc == FS_OK) {
        rc = fsio_write(f, "w", 1);
        int c = fsio_close(f);
        if (!rc) rc = c;
        int r2 = fsio_unlink(p);
        if (!rc) rc = r2;
    }
    return rc == FS_OK ? FS_OK : FS_EROFS;
}

/* ---- recovery: by name, folder by folder ----
 * In a folder: a parked old file ~HLxxxxx~NAME goes back to NAME when NAME is free (the replace was cut before the
 * new file took the name), else it goes (the new file has the name); then every temp ~HLxxxxx.NEW goes. Under the
 * journal each rename is whole, so a temp's chain is its own and unlinking it never frees another entry's clusters.
 * Bounded: each pass acts on one work file and lists the folder again. */
typedef struct { char hit[NAME_CAP + 12]; bool parked; } work_hit_t;
static bool find_work(void *ctx, const char *name, uint64_t size, bool is_dir) {
    (void)size;
    work_hit_t *w = ctx;
    if (is_dir) return true;
    size_t n = strlen(name);
    bool p = is_parked(name, n);
    if (!p && !is_temp(name, n)) return true;
    if (n >= sizeof w->hit) return true;
    if (!w->hit[0] || (p && !w->parked)) { memcpy(w->hit, name, n + 1); w->parked = p; }
    return true;                                 /* parked first: a whole listing decides which one */
}
static int clean_folder(const char *dir) {
    static work_hit_t w;
    static char a[PATH_CAP], b[PATH_CAP];
    for (int pass = 0; pass < 16; pass++) {
        memset(&w, 0, sizeof w);
        int rc = fsio_list(dir, find_work, &w);
        if (rc) return rc == FS_ENOENT ? FS_OK : rc;
        if (!w.hit[0]) return FS_OK;
        if (!join(a, dir, w.hit)) return FS_EINVAL;
        fsio_stat_t st;
        if (w.parked && join(b, dir, w.hit + 9) && fsio_stat(b, &st) == FS_ENOENT) {
            if ((rc = fsio_rename(a, b)) != FS_OK) return rc;
            LOGW("%s: a replace cut before it finished; the old design is back", b);
        } else if ((rc = fsio_unlink(a)) != FS_OK) return rc;
    }
    return FS_EIO;
}

/* Every folder down to FC_MAX_DEPTH (fc_begin refuses deeper ones), pre-order, without recursion: path[] holds the
 * folder being visited, idx[d] how many subfolders of level d were entered so far. A folder is cleaned before its
 * subfolders are listed, and a listing is never open while anything is changed. */
typedef struct { int want, seen; char name[NAME_CAP]; } nth_dir_t;
static bool nth_dir(void *ctx, const char *name, uint64_t size, bool is_dir) {
    (void)size;
    nth_dir_t *q = ctx;
    if (!is_dir || !strcmp(name, ".") || !strcmp(name, "..")) return true;
    if (q->seen++ < q->want) return true;
    snprintf(q->name, sizeof q->name, "%s", name);
    return false;
}
static int clean_tree(void) {
    static char path[PATH_CAP];
    static int idx[FC_MAX_DEPTH + 1];
    static nth_dir_t q;
    int d = 0, rc;
    path[0] = 0; idx[0] = 0;
    if ((rc = clean_folder("")) != FS_OK) return rc;
    for (;;) {
        q.want = idx[d]; q.seen = 0; q.name[0] = 0;
        rc = d < FC_MAX_DEPTH ? fsio_list(path, nth_dir, &q) : FS_OK;
        if (rc) return rc;
        size_t len = strlen(path);
        if (q.name[0] && len + 1 + strlen(q.name) < PATH_CAP) {
            if (len) path[len++] = '/';
            strcpy(path + len, q.name);
            idx[++d] = 0;
            if ((rc = clean_folder(path)) != FS_OK) return rc;
            continue;
        }
        if (d == 0) return FS_OK;
        char *sl = strrchr(path, '/');           /* climb back to the parent, on to its next subfolder */
        if (sl) *sl = 0; else path[0] = 0;
        idx[--d]++;
    }
}

int fc_recover(void) {
    int rc = clean_tree();
    if (rc) { s_left = true; return rc; }
    /* The stick's folder is hidden, so machines that list folders do not show it (review-3 minor). Once per
     * recovery, i.e. per mount: the attribute costs one directory write when it changes. */
    fsio_stat_t hs;
    if (fsio_stat(s_stick, &hs) == FS_OK && !hs.hidden) (void)fsio_set_hidden(s_stick, true);
    s_left = false;
    s_epoch++;                                   /* an upload begun before this (a card pulled and put back) is dead */
    s_open = NULL;                               /* its handle is freed by its abort (fc_abort: not live) */
    return FS_OK;
}

/* Work files to clean: only between operations (an open upload's temp is its own, not a leftover). */
bool fc_records_left(void) { return s_left && !s_open; }
int fc_settle(void) { return fc_records_left() ? fc_recover() : FS_OK; }

/* ---- upload ---- */
static void up_free(fc_up_t *u) {
    if (u == &s_up_store) __atomic_store_n(&s_up_used, false, __ATOMIC_RELEASE);
    else free(u);
}
int fc_begin(const char *dir, const char *longest_name, fc_up_t **out) {
    static char p[PATH_CAP];
    *out = NULL;
    if (s_open) return FS_EBUSY;
    if (!dir || strlen(dir) >= DIR_CAP || !longest_name || depth_of(dir) > FC_MAX_DEPTH) return FS_EINVAL;
    /* Work files left by an earlier cut or failed step: cleaned first, so none of them is mistaken for this send's. */
    if (fc_records_left() && fc_recover() != FS_OK) { diag_note('Y', FS_EIO); return FS_EIO; }
    if (!is_folder(dir)) return FS_ENOENT;
    /* the temp, the parked old file, the final name, and recovery's rename of the old file back */
    size_t m = name_slots(longest_name), need[] = { 1, 1 + (u16_units(longest_name) + 9 + 12) / 13, m, m };
    int rc = make_room(dir, need, 4);
    if (rc) { diag_note('K', rc); LOGW("begin: room %d", rc); return rc; }
    fc_up_t *u = NULL;
    if (!__atomic_exchange_n(&s_up_used, true, __ATOMIC_ACQ_REL)) { u = &s_up_store; memset(u, 0, sizeof *u); }
    else if (!(u = calloc(1, sizeof *u))) { diag_oom(sizeof *u); return FS_EIO; }
    u->epoch = s_epoch;
    snprintf(u->dir, sizeof u->dir, "%s", dir);
    rc = FS_EIO;
    for (int i = 0; i < 8; i++) {
        u->id = new_id();
        temp_name(p, u->dir, u->id);
        rc = fsio_create(p, true, &u->f);
        if (rc == FS_EEXIST) continue;                            /* a stray of the same id: pick another */
        if (rc) { s_left = true; (void)clean_folder(u->dir); break; }   /* a failed create may still land */
        s_open = u;
        *out = u;
        return FS_OK;
    }
    up_free(u);
    return rc;
}

int fc_write(fc_up_t *u, const void *p, size_t n) { return u && u->f ? fsio_write(u->f, p, n) : FS_EINVAL; }

int fc_close(fc_up_t *u) {
    if (!u) return FS_EINVAL;
    if (!u->f) return FS_OK;
    int rc = fsio_close(u->f);
    u->f = NULL;
    return rc;
}

int fc_open_temp(fc_up_t *u, fsio_file_t **f) {
    static char p[PATH_CAP];
    if (!u || u->f) return FS_EINVAL;
    temp_name(p, u->dir, u->id);
    return fsio_open_read(p, f);
}

static bool live(const fc_up_t *u) { return u == s_open && u->epoch == s_epoch; }
static void up_end(fc_up_t *u) {
    if (s_open == u) s_open = NULL;
    up_free(u);
}

void fc_abort(fc_up_t *u) {
    static char p[PATH_CAP];
    if (!u) return;
    if (u->f) { fsio_close(u->f); u->f = NULL; }
    if (!live(u)) { up_end(u); return; }         /* a mount-time recovery already removed what it had made */
    temp_name(p, u->dir, u->id);
    int rc = fsio_unlink(p);
    if (rc != FS_OK && rc != FS_ENOENT) s_left = true;           /* fc_settle removes it before the host has the card */
    up_end(u);
}

bool fc_path_in_use(const char *path) {
    static char a[DIR_CAP];
    static fsio_stat_t sp, sa;
    if (!s_open || !path) return false;
    size_t n = strlen(path);
    const char *d = s_open->dir;
    if (!n) return true;                                          /* the root holds everything */
    if (!strncasecmp(d, path, n) && (d[n] == 0 || d[n] == '/')) return true;   /* the folder or one above it */
    /* The same folder under another spelling (its 8.3 alias "EMBROI~1", self-attack on I5): compare the folder
     * objects, i.e. their first clusters, with the send's folder and each folder above it. */
    if (fsio_stat(path, &sp) != FS_OK || !sp.is_dir || !sp.cluster) return false;
    snprintf(a, sizeof a, "%s", d);
    for (;;) {
        if (fsio_stat(a, &sa) == FS_OK && sa.is_dir && sa.cluster == sp.cluster) return true;
        char *sl = strrchr(a, '/');
        if (!sl) return false;
        *sl = 0;
    }
}

/* ---- directory changes: one FatFs call each, whole under the journal ---- */

/* dir, or a folder above it, is the folder object whose first cluster is clu. */
static bool in_folder(const char *dir, uint32_t clu) {
    static char a[DIR_CAP];
    static fsio_stat_t sa;
    snprintf(a, sizeof a, "%s", dir);
    for (;;) {
        if (a[0] && fsio_stat(a, &sa) == FS_OK && sa.is_dir && sa.cluster == clu) return true;
        char *sl = strrchr(a, '/');
        if (!sl) return false;
        *sl = 0;
    }
}

int fc_relink(const char *sdir, const char *sname, const char *ddir, const char *dname) {
    static char s[PATH_CAP], d[PATH_CAP];
    if (!sdir || !sname || !ddir || !dname || fc_reserved_name(sname) || fc_reserved_name(dname)) return FS_EINVAL;
    if (fc_records_left() && fc_recover() != FS_OK) return FS_EIO;
    if (!join(s, sdir, sname) || !join(d, ddir, dname)) return FS_EINVAL;
    fsio_stat_t ss, sd;
    int rc = fsio_stat(s, &ss);
    if (rc) return rc;
    /* A folder moved into itself or below itself would leave the tree as a loop nothing can reach or free
     * (self-attack: FatFs's f_rename does not check it). Compared as folder objects, so no spelling gets past. */
    if (ss.is_dir && ss.cluster && in_folder(ddir, ss.cluster)) return FS_EINTO_SELF;
    if (!is_folder(ddir)) return FS_ENOENT;
    if (fsio_stat(d, &sd) == FS_OK) {
        if (strcasecmp(s, d)) return FS_EEXIST;
        if (!strcmp(s, d)) return FS_OK;                          /* nothing to do; a case-only change goes on */
    }
    size_t need[] = { name_slots(dname) };
    if ((rc = make_room(ddir, need, 1)) != FS_OK) return rc;     /* no growth inside f_rename */
    return fsio_rename(s, d);
}

int fc_mkdir(const char *parent, const char *name) {
    static char p[PATH_CAP];
    if (!parent || !name || fc_reserved_name(name) || !join(p, parent, name)) return FS_EINVAL;
    fsio_stat_t st;
    if (fsio_stat(p, &st) == FS_OK) return FS_EEXIST;
    if (!is_folder(parent)) return FS_ENOENT;
    /* The new folder's own cluster is zeroed by FatFs before its entry is written (f_mkdir: create_chain, dir_clear,
     * then dir_register), so a cut leaves a lost cluster at most. Only the parent's growth needs the guard. */
    size_t need[] = { name_slots(name) };
    int rc = make_room(parent, need, 1);
    return rc ? rc : fsio_mkdir(p);
}

int fc_remove(const char *path) {
    /* f_unlink removes the entry first and frees the chain second: a cut leaves lost clusters at most, never an entry
     * on freed clusters. A folder must be empty (FatFs refuses otherwise). The open upload's folder and its temp are
     * never removed by anyone but the upload itself (review-3 I5). */
    if (!path) return FS_EINVAL;
    if (fc_records_left() && fc_recover() != FS_OK) return FS_EIO;   /* a parked file must not come back over it */
    if (fc_path_in_use(path)) return FS_EINUSE;
    const char *leaf = strrchr(path, '/');
    if (fc_reserved_name(leaf ? leaf + 1 : path)) return FS_EINVAL;
    return fsio_unlink(path);
}

/* ---- commit: temp -> name, the old file parked under a work name that says where it goes back ---- */
int fc_commit(fc_up_t *u, const char *name, bool replace, int64_t mtime, bool *replaced) {
    static char t[PATH_CAP], n[PATH_CAP], o[PATH_CAP];
    static fsio_stat_t sn, st;
    if (replaced) *replaced = false;
    if (!u || !name || !*name || strlen(name) >= NAME_CAP) { fc_abort(u); return FS_EINVAL; }
    int rc = fc_close(u);
    if (!rc && !live(u)) rc = FS_EIO;
    if (rc) { fc_abort(u); return rc; }
    temp_name(t, u->dir, u->id);
    if (!join(n, u->dir, name)) { fc_abort(u); return FS_EINVAL; }
    /* The name, checked on the volume as it is now: the host is detached and the volume was re-mounted when the disk
     * was claimed, so a file the machine saved a moment ago is seen here (review-2 M3). */
    bool had = fsio_stat(n, &sn) == FS_OK;
    if (had && (sn.is_dir || !replace)) return FS_EEXIST;          /* the upload stays open for another name */
    if (had && sn.read_only) { fc_abort(u); return FS_EROFS; }
    if (had && (u16_units(name) + 9 > LFN_MAX || !parked_name(o, u->dir, u->id, name))) { fc_abort(u); return FS_EINVAL; }
    /* Room again for what the commit and its recovery add (the parked old file, the name, the name back): begin made
     * it, and nothing but this upload changes the folder meanwhile; checked all the same, it costs one folder read. */
    size_t m = name_slots(name), need[] = { 1 + (u16_units(name) + 9 + 12) / 13, m, m };
    if ((rc = make_room(u->dir, need, 3)) != FS_OK) { fc_abort(u); return rc; }
    /* The temp's last touches while it is still a temp: its date, and no longer hidden (a rename copies the
     * attributes). A cut here leaves a temp that recovery removes. */
    if (mtime) (void)fsio_set_mtime(t, mtime);
    if ((rc = fsio_set_hidden(t, false)) != FS_OK) { fc_abort(u); return rc; }
    if ((rc = fsio_stat(t, &st)) != FS_OK) { fc_abort(u); return rc; }
    /* From here an error is never taken at its word: a FatFs call that failed may have left its change in FatFs's
     * window, and the next call writes it out (review-3 test_dirops). So the folder is cleaned by name. */
    if ((had && (rc = fsio_rename(n, o)) != FS_OK) || (rc = fsio_rename(t, n)) != FS_OK) {
        static char dir[DIR_CAP];
        snprintf(dir, sizeof dir, "%s", u->dir);
        up_end(u);
        LOGW("commit step failed (%d); the folder is cleaned by name", rc);
        s_left = true;
        if (clean_folder(dir) == FS_OK) s_left = false;
        /* the step may have landed after all: the new file under the name is a saved design (review-4 S2) */
        if (fsio_stat(n, &sn) == FS_OK && !sn.is_dir && sn.cluster == st.cluster && sn.size == st.size &&
            sn.stamp == st.stamp) {
            if (replaced) *replaced = had;
            return FS_OK;
        }
        return rc;
    }
    up_end(u);
    if (replaced) *replaced = had;
    if (had && fsio_unlink(o) != FS_OK) {
        LOGW("old copy not removed; recovery removes it before the host sees the card");
        s_left = true;                                              /* fc_settle unlinks the parked file */
    }
    return FS_OK;
}
