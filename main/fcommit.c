/* The file commit and its recovery. See fcommit.h and docs/app-link/design.md "File commit" for the procedure and
 * the cut-point table; every rule below is checked by test/host/test_fcommit.c, which cuts the power at every sector
 * write of a send and of a replace on the real FatFs and runs fc_recover afterwards. */
#include "fcommit.h"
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

struct fc_up {
    fsio_file_t *f;
    uint32_t id;
    uint32_t epoch;                              /* s_epoch at begin: a recovery since then owns the records */
    char dir[DIR_CAP];
};

static char s_stick[64] = ".hooploop";
static fc_up_t *s_open;                          /* the one upload in progress */
static uint32_t s_epoch;

void fc_init(const char *stick_dir) {
    if (stick_dir) snprintf(s_stick, sizeof s_stick, "%s", stick_dir);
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
static void reserved(char *out, const char *dir, uint32_t id, const char *ext) {
    char n[16];
    snprintf(n, sizeof n, FC_TEMP_PREFIX "%05lX.%s", (unsigned long)(id & 0xFFFFF), ext);
    join(out, dir, n);
}

static bool is_placeholder(const char *name) {
    if (!name || strncasecmp(name, FC_TEMP_PREFIX "G", 4)) return false;
    for (int i = 4; i < 8; i++) if (!isxdigit((unsigned char)name[i])) return false;
    return name[8] == '.' && !strcasecmp(name + 9, "TMP") && !name[12];
}
int fc_probe_writable(void) {
    char p[PATH_CAP];
    if (!join(p, s_stick, "WPROBE.JNL")) return FS_EINVAL;
    (void)fsio_unlink(p);                        /* a cut between create and unlink leaves it: harmless */
    fsio_file_t *f;
    int rc = fsio_create(p, true, &f);
    if (rc == FS_ENOENT) { (void)fsio_mkdir(s_stick); rc = fsio_create(p, true, &f); }
    if (rc == FS_OK) {
        rc = fsio_write(f, "w", 1);
        int c = fsio_close(f);
        if (!rc) rc = c;
        int r2 = fsio_unlink(p);
        if (!rc) rc = r2;
    }
    return rc == FS_OK ? FS_OK : FS_EROFS;
}

/* FAT looks names up case-insensitively and drops trailing dots and spaces ("~hl0001a.new. " is the temp's entry), so
 * the test is made on the name as FAT would store it, in any case (review-3 I6). The reserved names are pure 8.3
 * entries (no long name), so they have no other alias. */
bool fc_reserved_name(const char *name) {
    if (!name) return false;
    char b[16];
    size_t n = strlen(name);
    while (n && (name[n - 1] == '.' || name[n - 1] == ' ')) n--;
    if (n != 12) return false;
    memcpy(b, name, n); b[n] = 0;
    if (is_placeholder(b)) return true;
    if (strncasecmp(b, FC_TEMP_PREFIX, 3)) return false;
    for (int i = 3; i < 8; i++) if (!isxdigit((unsigned char)b[i])) return false;
    return b[8] == '.' && (!strcasecmp(b + 9, "NEW") || !strcasecmp(b + 9, "OLD"));
}

/* ---- records: R (RECV.JNL) and C (COMMIT.JNL) in the stick's folder ----
 * "HLJ1" kind id dir name crc32. Each is written once as a new file and closed (f_sync) before the step it guards,
 * and never rewritten in place, so a torn write can only make it unreadable: an unreadable record is treated as
 * absent, which is right because the step it guards had not started. */
enum { REC_R = 'R', REC_C = 'C', REC_G = 'G' };
/* id: the upload's id (R, C), or for G the folder's cluster count before it grew. */
typedef struct { uint8_t kind; uint32_t id; char dir[DIR_CAP]; char name[NAME_CAP]; } rec_t;

static uint32_t crc32(uint32_t c, const uint8_t *p, size_t n) {
    c = ~c;
    while (n--) { c ^= *p++; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1))); }
    return ~c;
}
static void rec_path(char *out, uint8_t kind) {
    join(out, s_stick, kind == REC_R ? "RECV.JNL" : kind == REC_C ? "COMMIT.JNL" : "GROW.JNL");
}

static int rec_write(const rec_t *r) {
    uint8_t b[16 + DIR_CAP + NAME_CAP];
    size_t dl = strlen(r->dir), nl = strlen(r->name), n = 0;
    memcpy(b, "HLJ1", 4); n = 4;
    b[n++] = r->kind;
    for (int i = 0; i < 4; i++) b[n++] = (uint8_t)(r->id >> (8 * i));
    b[n++] = (uint8_t)dl; b[n++] = (uint8_t)(dl >> 8); memcpy(b + n, r->dir, dl); n += dl;
    b[n++] = (uint8_t)nl; b[n++] = (uint8_t)(nl >> 8); memcpy(b + n, r->name, nl); n += nl;
    uint32_t c = crc32(0, b, n);
    for (int i = 0; i < 4; i++) b[n++] = (uint8_t)(c >> (8 * i));
    char p[PATH_CAP];
    rec_path(p, r->kind);
    (void)fsio_unlink(p);                        /* a record is never rewritten in place */
    fsio_file_t *f;
    int rc = fsio_create(p, false, &f);
    if (rc == FS_ENOENT) { (void)fsio_mkdir(s_stick); rc = fsio_create(p, false, &f); }
    if (rc) { LOGW("record %c: create %d", r->kind, rc); return rc; }
    rc = fsio_write(f, b, n);
    int rc2 = fsio_close(f);                     /* f_sync: the record is on the card before the step it guards */
    if (!rc) rc = rc2;
    if (rc) (void)fsio_unlink(p);
    return rc;
}

/* true: a complete, valid record. */
static bool rec_read(uint8_t kind, rec_t *r) {
    char p[PATH_CAP];
    rec_path(p, kind);
    fsio_file_t *f;
    if (fsio_open_read(p, &f)) return false;
    uint8_t b[16 + DIR_CAP + NAME_CAP];
    size_t got = 0;
    int rc = fsio_read(f, b, sizeof b, &got);
    fsio_close(f);
    if (rc || got < 4 + 1 + 4 + 2 + 2 + 4 || memcmp(b, "HLJ1", 4) || b[4] != kind) return false;
    uint32_t want = (uint32_t)b[got - 4] | (uint32_t)b[got - 3] << 8 | (uint32_t)b[got - 2] << 16 | (uint32_t)b[got - 1] << 24;
    if (crc32(0, b, got - 4) != want) return false;
    size_t n = 5;
    r->kind = kind;
    r->id = (uint32_t)b[n] | (uint32_t)b[n + 1] << 8 | (uint32_t)b[n + 2] << 16 | (uint32_t)b[n + 3] << 24; n += 4;
    size_t dl = (size_t)b[n] | (size_t)b[n + 1] << 8; n += 2;
    if (dl >= DIR_CAP || n + dl + 2 > got - 4) return false;
    memcpy(r->dir, b + n, dl); r->dir[dl] = 0; n += dl;
    size_t nl = (size_t)b[n] | (size_t)b[n + 1] << 8; n += 2;
    if (nl >= NAME_CAP || n + nl != got - 4) return false;
    memcpy(r->name, b + n, nl); r->name[nl] = 0;
    return true;
}
static void rec_drop(uint8_t kind) {
    char p[PATH_CAP];
    rec_path(p, kind);
    (void)fsio_unlink(p);
}

/* ---- room: the folder never grows during a send ----
 * FatFs grows a folder by linking a new cluster into its chain (FAT written) and only then zeroing it (ff.c dir_next
 * -> create_chain -> dir_clear). A cut between the two leaves the folder with a cluster of old bytes, which every FAT
 * driver reads as entries when the folder had no free slot left to end it: garbage files pointing at other files'
 * clusters (test_fcommit's "full folder" layouts show it). So before a send, the folder must already have room for
 * every entry the commit and its recovery may add: the temp (1 slot), the parked old file (1) and the final name
 * twice (the rename, and recovery's rename back), each first-fit as FatFs allocates. When it has not, the folder is
 * grown first, under record G (GROW.JNL: folder, cluster count before): placeholder files ~HLGxxxx.TMP (empty,
 * 8.3, so one slot and no cluster each) are created until the room is there, then removed. A cut in that phase is
 * repaired by fc_recover: every cluster after the recorded count is zeroed (it holds placeholders at most), the
 * placeholders are removed, G goes. */
static size_t name_slots(const char *name) {
    size_t u16 = 0;                              /* UTF-16 units of the UTF-8 name (4-byte sequences are 2 units) */
    for (const unsigned char *q = (const unsigned char *)name; *q; q++) {
        if ((*q & 0xC0) != 0x80) u16++;
        if (*q >= 0xF0) u16++;
    }
    return 1 + (u16 + 12) / 13;                  /* the short entry and the long-name parts */
}
static bool fits(const uint8_t *slots, size_t n, size_t need[], int k) {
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
static int room_ok(const char *dir, const char *name, bool *ok, uint32_t *nclus) {
    uint8_t *slots; size_t n;
    int rc = fsio_dir_layout(dir, nclus, &slots, &n);
    if (rc) return rc;
    size_t m = name_slots(name), need[] = { 1, 1, m, m };
    *ok = *nclus == 0 || fits(slots, n, need, 4);   /* a fixed root cannot grow: FatFs refuses, nothing is linked */
    free(slots);
    return FS_OK;
}
typedef struct { const char *dir; int n; } ph_t;
static bool ph_fn(void *ctx, const char *name, uint64_t size) {
    (void)size;
    ph_t *p = ctx;
    if (!is_placeholder(name)) return true;
    char q[PATH_CAP];
    if (join(q, p->dir, name) && fsio_unlink(q) == FS_OK) p->n++;
    return true;
}
static void drop_placeholders(const char *dir) {
    for (int i = 0; i < 64; i++) {               /* unlinking while listing may skip some: list again */
        ph_t p = { .dir = dir };
        if (fsio_list(dir, ph_fn, &p) || !p.n) return;
    }
}
#define MAX_PLACEHOLDERS 4096
#define MAX_GROWS        4
static int make_room(const char *dir, const char *name) {
    bool ok; uint32_t n0;
    int rc = room_ok(dir, name, &ok, &n0);
    if (rc || ok) return rc;
    rec_t g = { .kind = REC_G, .id = n0 };
    snprintf(g.dir, sizeof g.dir, "%s", dir);
    if ((rc = rec_write(&g)) != FS_OK) return rc;
    /* Each round adds placeholders until FatFs has linked (and zeroed) one more cluster, then removes them all: their
     * slots, old and new, are free again, and the room is measured without them. One round is enough unless the
     * name's entries need more than one cluster's worth of contiguous slots. */
    int next = 0;
    for (int round = 0; round < MAX_GROWS && !rc && !ok; round++) {
        uint32_t before, now = 0;
        if ((rc = fsio_dir_clusters(dir, &before)) != FS_OK) break;
        for (; next < MAX_PLACEHOLDERS && !rc; next++) {
            char nm[16], p[PATH_CAP];
            snprintf(nm, sizeof nm, FC_TEMP_PREFIX "G%04X.TMP", next);
            fsio_file_t *f;
            if (!join(p, dir, nm)) { rc = FS_EINVAL; break; }
            rc = fsio_create(p, true, &f);
            if (rc == FS_EEXIST) { rc = FS_OK; continue; }
            if (!rc) rc = fsio_close(f);
            if (!rc) rc = fsio_dir_clusters(dir, &now);   /* the FAT chain only: cheap */
            if (!rc && now > before) { next++; break; }
        }
        drop_placeholders(dir);
        uint32_t c;
        if (!rc) rc = room_ok(dir, name, &ok, &c);
        if (!rc && now <= before) rc = FS_EIO;            /* no growth: the folder cannot grow (a full card) */
    }
    if (!rc && !ok) rc = FS_EIO;
    if (rc) LOGW("make_room: %d", rc);
    if (!rc) rec_drop(REC_G);                    /* on an error G stays: fc_recover zeroes what grew */
    else (void)fc_recover();
    return rc;
}

/* ---- upload ---- */
int fc_begin(const char *dir, const char *longest_name, fc_up_t **out) {
    *out = NULL;
    if (s_open) return FS_EBUSY;
    if (!dir || strlen(dir) >= DIR_CAP || !longest_name) return FS_EINVAL;
    /* Records left by an earlier cut that the mount-time recovery could not finish: try once more, and refuse to
     * start another file on top of them (their names would be overwritten). */
    char p[PATH_CAP];
    fsio_stat_t st;
    rec_path(p, REC_C);
    bool c = fsio_stat(p, &st) == FS_OK;
    rec_path(p, REC_R);
    bool r = fsio_stat(p, &st) == FS_OK;
    rec_path(p, REC_G);
    bool g = fsio_stat(p, &st) == FS_OK;
    if ((c || r || g) && fc_recover() != FS_OK) return FS_EIO;
    if (fsio_stat(dir, &st) != FS_OK || !st.is_dir) return FS_ENOENT;
    int rc0 = make_room(dir, longest_name);
    if (rc0) LOGW("begin: room %d", rc0);
    if (rc0) return rc0;
    fc_up_t *u = calloc(1, sizeof *u);
    if (!u) return FS_EIO;
    u->epoch = s_epoch;
    snprintf(u->dir, sizeof u->dir, "%s", dir);
    int rc = FS_EIO;
    for (int i = 0; i < 8; i++) {
        u->id = new_id();
        reserved(p, u->dir, u->id, "NEW");
        if (fsio_stat(p, &st) == FS_OK) continue;                 /* a stray of the same id: pick another */
        reserved(p, u->dir, u->id, "OLD");
        if (fsio_stat(p, &st) == FS_OK) continue;
        rec_t rec = { .kind = REC_R, .id = u->id };
        snprintf(rec.dir, sizeof rec.dir, "%s", u->dir);
        if ((rc = rec_write(&rec)) != FS_OK) break;               /* R before the temp: no temp without a record */
        reserved(p, u->dir, u->id, "NEW");
        rc = fsio_create(p, true, &u->f);
        if (rc) { rec_drop(REC_R); break; }
        s_open = u;
        *out = u;
        return FS_OK;
    }
    free(u);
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
    if (!u || u->f) return FS_EINVAL;
    char p[PATH_CAP];
    reserved(p, u->dir, u->id, "NEW");
    return fsio_open_read(p, f);
}

static bool live(const fc_up_t *u) { return u == s_open && u->epoch == s_epoch; }
static void up_end(fc_up_t *u) {
    if (s_open == u) s_open = NULL;
    free(u);
}

void fc_abort(fc_up_t *u) {
    if (!u) return;
    if (u->f) { fsio_close(u->f); u->f = NULL; }
    if (!live(u)) { up_end(u); return; }         /* a mount-time recovery already removed what it had made */
    char p[PATH_CAP];
    reserved(p, u->dir, u->id, "NEW");
    (void)fsio_unlink(p);                        /* the temp never had another name: its chain is its own */
    rec_drop(REC_R);
    up_end(u);
}

/* Recovery of one commit (record C): dir, id, final name. States and the decision for each are the cut-point table
 * in design.md; the two rules that keep it safe:
 *  - an entry is only ever unlinked (chain freed) when no other entry has the same first cluster; a duplicate entry
 *    is dropped with fsio_forget, which leaves the chain to the entry that stays;
 *  - before the new file has the name (T still exists on its own chain) the commit is rolled back (the old file gets
 *    its name back, the temp goes); once the rename of T has written N, it is rolled forward (the .OLD goes). */
static bool shares(const fsio_stat_t *a, const fsio_stat_t *b) { return a->cluster && a->cluster == b->cluster; }

/* A torn removal of a long-named entry (FatFs removes the long-name parts front to back, then the short entry; a cut
 * between two sector writes) leaves the short entry alive under its 8.3 alias, on the same chain as the entry the
 * rename had already written. Any entry other than `keep` and the reserved names that has x's first cluster is such a
 * remnant: it is forgotten (never unlinked: the chain belongs to the entry that stays). Only same-size entries are
 * opened, so a big folder costs one listing. */
typedef struct { const char *dir, *keep; const fsio_stat_t *x; char hit[NAME_CAP]; } rem_t;
static bool rem_fn(void *ctx, const char *name, uint64_t size) {
    rem_t *r = ctx;
    if (size != r->x->size || fc_reserved_name(name) || !strcmp(name, r->keep)) return true;
    char p[PATH_CAP];
    fsio_stat_t st;
    if (!join(p, r->dir, name) || fsio_stat(p, &st) != FS_OK || st.cluster != r->x->cluster) return true;
    snprintf(r->hit, sizeof r->hit, "%s", name);
    return false;
}
static int drop_remnants(const char *dir, const char *keep, const fsio_stat_t *x) {
    if (!x->cluster) return FS_OK;
    for (int i = 0; i < 4; i++) {
        rem_t r = { .dir = dir, .keep = keep, .x = x };
        int rc = fsio_list(dir, rem_fn, &r);
        if (rc) return rc;
        if (!r.hit[0]) return FS_OK;
        char p[PATH_CAP];
        if (!join(p, dir, r.hit) || (rc = fsio_forget(p)) != FS_OK) return rc;
        LOGW("dropped a torn entry %s", r.hit);
    }
    return FS_EIO;
}

static int recover_commit(const rec_t *c) {
    char t[PATH_CAP], n[PATH_CAP], o[PATH_CAP];
    reserved(t, c->dir, c->id, "NEW");
    reserved(o, c->dir, c->id, "OLD");
    if (!join(n, c->dir, c->name)) return FS_EINVAL;
    fsio_stat_t st, sn, so;
    bool ht = fsio_stat(t, &st) == FS_OK, ho = fsio_stat(o, &so) == FS_OK;
    int rc = FS_OK;
    if (ht && (rc = drop_remnants(c->dir, c->name, &st)) != FS_OK) return rc;
    if (ho && (rc = drop_remnants(c->dir, c->name, &so)) != FS_OK) return rc;
    bool hn = fsio_stat(n, &sn) == FS_OK;
    if (ht && hn && shares(&st, &sn)) {
        /* The rename T -> N wrote N's entry, the cut came before T's entry was removed: forward. */
        rc = fsio_forget(t);
        if (!rc && ho) rc = shares(&so, &sn) ? fsio_forget(o) : fsio_unlink(o);
        return rc;
    }
    if (ht) {
        /* N is not the new file yet: back. The old file (if any) gets its name back. */
        if (ho) {
            if (hn) rc = shares(&so, &sn) ? fsio_forget(o) : FS_OK;   /* N, O are one file: drop the O entry */
            else rc = fsio_rename(o, n);
            if (rc) return rc;
            if (hn && !shares(&so, &sn)) LOGW("kept %s: it is not the old file", o);   /* cannot happen; keep data */
        }
        return fsio_unlink(t);
    }
    /* T is gone: the new file has the name (or the send never reached the rename and T was already removed). */
    if (ho) {
        if (hn) rc = shares(&so, &sn) ? fsio_forget(o) : fsio_unlink(o);
        else rc = fsio_rename(o, n);             /* no file has the name: never leave neither */
    }
    return rc;
}

int fc_recover(void) {
    rec_t c, r, g;
    int rc = FS_OK;
    if (rec_read(REC_G, &g)) {
        /* A grow phase was cut: what grew holds placeholders at most (and may hold old bytes): zero it, then the
         * placeholders in the old clusters go. Nothing else of this send exists yet (R comes after G is dropped). */
        if ((rc = fsio_dir_zero_after(g.dir, g.id)) != FS_OK) return rc;
        drop_placeholders(g.dir);
        rec_drop(REC_G);
    }
    if (rec_read(REC_C, &c)) rc = recover_commit(&c);
    if (rc) return rc;
    if (rec_read(REC_R, &r)) {
        /* No valid C: no rename of this upload ever started, so its temp (if it exists) has a chain of its own. With a
         * valid C, recover_commit has dealt with it and T is gone or forgotten. */
        char t[PATH_CAP];
        fsio_stat_t st;
        reserved(t, r.dir, r.id, "NEW");
        if (fsio_stat(t, &st) == FS_OK && (rc = fsio_unlink(t)) != FS_OK) return rc;
    }
    rec_drop(REC_C);                             /* C before R: R alone is still safe to act on (see above) */
    rec_drop(REC_R);
    s_epoch++;                                   /* an upload begun before this (a card pulled and put back) is dead */
    s_open = NULL;                               /* its handle is freed by its abort (fc_abort: not live) */
    return FS_OK;
}

int fc_commit(fc_up_t *u, const char *name, bool replace, int64_t mtime, bool *replaced) {
    if (replaced) *replaced = false;
    if (!u || !name || !*name || strlen(name) >= NAME_CAP) { fc_abort(u); return FS_EINVAL; }
    int rc = fc_close(u);
    if (!rc && !live(u)) rc = FS_EIO;
    if (rc) { fc_abort(u); return rc; }
    char t[PATH_CAP], n[PATH_CAP], o[PATH_CAP];
    reserved(t, u->dir, u->id, "NEW");
    reserved(o, u->dir, u->id, "OLD");
    if (!join(n, u->dir, name)) { fc_abort(u); return FS_EINVAL; }
    /* The name, checked on the volume as it is now: the host is detached and the volume was re-mounted when the disk
     * was claimed, so a file the machine saved a moment ago is seen here (review-2 M3). */
    fsio_stat_t sn;
    bool had = fsio_stat(n, &sn) == FS_OK;
    if (had && (sn.is_dir || !replace)) return FS_EEXIST;          /* the upload stays open for another name */
    if (had && sn.read_only) { fc_abort(u); return FS_EROFS; }
    /* The temp's last touches while it is still a temp: its date, and no longer hidden (a rename copies the
     * attributes). A cut here leaves a temp that recovery removes. */
    if (mtime) (void)fsio_set_mtime(t, mtime);
    if ((rc = fsio_set_hidden(t, false)) != FS_OK) { fc_abort(u); return rc; }
    rec_t c = { .kind = REC_C, .id = u->id };
    snprintf(c.dir, sizeof c.dir, "%s", u->dir);
    snprintf(c.name, sizeof c.name, "%s", name);
    if ((rc = rec_write(&c)) != FS_OK) { fc_abort(u); return rc; }
    if (had && (rc = fsio_rename(n, o)) != FS_OK) {                 /* old file aside, same folder */
        rec_drop(REC_C); fc_abort(u); return rc;
    }
    if ((rc = fsio_rename(t, n)) != FS_OK) {                        /* the new file takes the name */
        if (had && fsio_rename(o, n) != FS_OK) {
            LOGW("put-back failed; the next mount restores the old file");
            up_end(u);                                              /* C and R stay for fc_recover */
            return rc;
        }
        rec_drop(REC_C); fc_abort(u); return rc;
    }
    if (had && fsio_unlink(o) != FS_OK) {
        LOGW("old copy not removed; the next mount removes it");
        up_end(u);                                                  /* C stays: recovery unlinks the .OLD */
        if (replaced) *replaced = true;
        return FS_OK;
    }
    rec_drop(REC_C);
    rec_drop(REC_R);
    if (replaced) *replaced = had;
    up_end(u);
    return FS_OK;
}
