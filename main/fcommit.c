/* The file commit, the journaled directory changes (move, rename, mkdir, remove) and their recovery. See fcommit.h and
 * docs/app-link/design.md "File commit" / "Directory changes" for the procedure, the record format and the cut-point
 * tables; every rule below is checked by test/host/test_fcommit.c and test/host/test_review3.c, which cut the power
 * at every sector write (and inside the recovery) on the real FatFs and run fc_recover afterwards.
 *
 * Stack (review-3 M1): everything here runs under the SD lock, one call at a time, and no function in this file
 * calls itself or shares a buffer with a function it calls, so paths and records live in static storage, one set per
 * function. tools/stack_gate.py checks the resulting depth against each task's stack on the real Xtensa build. */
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
static bool s_left;                              /* a record may be on the card (written, or a drop failed) */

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

static void reserved(char *out, const char *dir, uint32_t id, const char *ext) {
    char n[16];
    snprintf(n, sizeof n, FC_TEMP_PREFIX "%05lX.%s", (unsigned long)(id & 0xFFFFF), ext);
    join(out, dir, n);
}

/* ~HLGxxxx.TMP: the grow placeholders of the earlier design. Nothing makes them now; the names stay reserved so a
 * card that has one never shows it to the app. */
static bool is_placeholder(const char *name) {
    if (strncasecmp(name, FC_TEMP_PREFIX "G", 4)) return false;
    for (int i = 4; i < 8; i++) if (!isxdigit((unsigned char)name[i])) return false;
    return name[8] == '.' && !strcasecmp(name + 9, "TMP") && !name[12];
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
    return b[8] == '.' && (!strcasecmp(b + 9, "NEW") || !strcasecmp(b + 9, "OLD") || !strcasecmp(b + 9, "MOV"));
}

/* ---- room: no folder grows while an entry is being added ----
 * FatFs grows a folder by linking a new cluster into its chain (FAT written) and only then zeroing it (ff.c dir_next
 * -> create_chain -> dir_clear). A cut between the two leaves the folder with a cluster of old bytes, which every FAT
 * driver reads as entries: garbage files pointing at other files' clusters (review-3 P3). So before ANY operation
 * adds an entry to a folder (a send's temp and final name, a move's destination, a new folder's parent, a record in
 * the stick's folder), the folder must already have room for every entry the operation and its recovery may add,
 * first-fit as FatFs allocates. When it has not, the folder is grown by fsio_dir_extend, which zeroes a free cluster
 * BEFORE it links it: a cut at any sector leaves either the old folder or a longer one whose new cluster reads as
 * free slots. No record is needed for that, so none can go stale (review-3 M3). */
static size_t name_slots(const char *name) {
    size_t u16 = 0;                              /* UTF-16 units of the UTF-8 name (4-byte sequences are 2 units) */
    for (const unsigned char *q = (const unsigned char *)name; *q; q++) {
        if ((*q & 0xC0) != 0x80) u16++;
        if (*q >= 0xF0) u16++;
    }
    return 1 + (u16 + 12) / 13;                  /* the short entry and the long-name parts */
}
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

/* ---- records: R (RECV.JNL), C (COMMIT.JNL), M (MOVE.JNL) in the stick's folder ----
 * "HLJ2" kind id | dir name dir2 name2 (u16 length + bytes each) | identity a, b (cluster u32, size u32, stamp u32,
 * flags u8 each) | crc32. Each is written once as a new file and closed (f_sync) before the step it guards, and never
 * rewritten in place, so a torn write can only make it unreadable: an unreadable record is treated as absent, which
 * is right because the step it guards had not started. A record is dropped only after its step finished; a failed
 * drop is never ignored (review-3 M3): it is reported, and recovery runs again before the host is given the card
 * (fc_settle). Recovery acts only on entries whose identity (cluster, size, stamp) matches what the record says, so a
 * record that outlived its operation never acts on a file saved later: it is removed and nothing else is touched. */
enum { REC_R = 'R', REC_C = 'C', REC_M = 'M', REC_G = 'G' };
enum { ID_PRESENT = 1, ID_DIR = 2 };
typedef struct { uint32_t cluster, size, stamp; uint8_t flags; } ident_t;
typedef struct {
    uint8_t kind; uint32_t id;
    char dir[DIR_CAP], name[NAME_CAP];           /* R: folder; C: folder + final name; M: source folder + name */
    char dir2[DIR_CAP], name2[NAME_CAP];         /* M: destination folder + name */
    ident_t a, b;                                /* C: a = the new file (temp), b = the old file; M: a = the object */
} rec_t;
#define REC_MAX (4 + 1 + 4 + 2 * (2 + DIR_CAP) + 2 * (2 + NAME_CAP) + 2 * 13 + 4)

static uint32_t crc32(uint32_t c, const uint8_t *p, size_t n) {
    c = ~c;
    while (n--) { c ^= *p++; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1))); }
    return ~c;
}
static const char *rec_file(uint8_t kind) {
    return kind == REC_R ? "RECV.JNL" : kind == REC_C ? "COMMIT.JNL" : kind == REC_M ? "MOVE.JNL" : "GROW.JNL";
}
static void put32(uint8_t *b, size_t *n, uint32_t v) { for (int i = 0; i < 4; i++) b[(*n)++] = (uint8_t)(v >> (8 * i)); }
static uint32_t get32(const uint8_t *b) { return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24; }
static void put_s(uint8_t *b, size_t *n, const char *s) {
    size_t l = strlen(s);
    b[(*n)++] = (uint8_t)l; b[(*n)++] = (uint8_t)(l >> 8);
    memcpy(b + *n, s, l); *n += l;
}
static bool get_s(const uint8_t *b, size_t end, size_t *n, char *out, size_t cap) {
    if (*n + 2 > end) return false;
    size_t l = (size_t)b[*n] | (size_t)b[*n + 1] << 8;
    *n += 2;
    if (l >= cap || *n + l > end) return false;
    memcpy(out, b + *n, l); out[l] = 0; *n += l;
    return true;
}
static void put_id(uint8_t *b, size_t *n, const ident_t *x) {
    put32(b, n, x->cluster); put32(b, n, x->size); put32(b, n, x->stamp); b[(*n)++] = x->flags;
}
static bool get_id(const uint8_t *b, size_t end, size_t *n, ident_t *x) {
    if (*n + 13 > end) return false;
    x->cluster = get32(b + *n); x->size = get32(b + *n + 4); x->stamp = get32(b + *n + 8); x->flags = b[*n + 12];
    *n += 13;
    return true;
}
static ident_t ident_of(const fsio_stat_t *st) {
    ident_t x = { st->cluster, (uint32_t)st->size, st->stamp, (uint8_t)(ID_PRESENT | (st->is_dir ? ID_DIR : 0)) };
    return x;
}
/* The entry is the object the record names: the same chain (or the same empty file), size and stamp. */
static bool is_obj(const fsio_stat_t *st, const ident_t *x) {
    return (x->flags & ID_PRESENT) && st->is_dir == !!(x->flags & ID_DIR) && st->cluster == x->cluster &&
           (st->is_dir || (uint32_t)st->size == x->size) && st->stamp == x->stamp;
}

static int rec_drop(uint8_t kind) {
    static char p[PATH_CAP];
    join(p, s_stick, rec_file(kind));
    int rc = fsio_unlink(p);
    if (rc == FS_ENOENT) rc = FS_OK;
    if (rc) { s_left = true; LOGW("record %c: drop %d", kind, rc); }
    return rc;
}

/* The stick's folder, made like any folder (its parent is given room first). */
static int stick_dir(void) {
    fsio_stat_t st;
    if (fsio_stat(s_stick, &st) == FS_OK) return FS_OK;
    size_t need[] = { 2 };                       /* ".hooploop": its long name and its short entry */
    int rc = make_room("", need, 1);
    if (!rc) rc = fsio_mkdir(s_stick);
    if (!rc) (void)fsio_set_hidden(s_stick, true);   /* hidden from the first send on, not from the next mount */
    return rc == FS_EEXIST ? FS_OK : rc;
}

static int rec_write(const rec_t *r) {
    static uint8_t b[REC_MAX];
    static char p[PATH_CAP];
    size_t n = 0;
    memcpy(b, "HLJ2", 4); n = 4;
    b[n++] = r->kind;
    put32(b, &n, r->id);
    put_s(b, &n, r->dir); put_s(b, &n, r->name); put_s(b, &n, r->dir2); put_s(b, &n, r->name2);
    put_id(b, &n, &r->a); put_id(b, &n, &r->b);
    uint32_t c = crc32(0, b, n);
    put32(b, &n, c);
    int rc = rec_drop(r->kind);                  /* a record is never rewritten in place */
    if (rc) return rc;
    static const size_t one[] = { 1 };           /* RECV.JNL / COMMIT.JNL / MOVE.JNL: 8.3, one slot */
    if ((rc = stick_dir()) != FS_OK || (rc = make_room(s_stick, one, 1)) != FS_OK) return rc;
    join(p, s_stick, rec_file(r->kind));
    fsio_file_t *f;
    s_left = true;
    if ((rc = fsio_create(p, false, &f)) != FS_OK) { LOGW("record %c: create %d", r->kind, rc); return rc; }
    rc = fsio_write(f, b, n);
    int rc2 = fsio_close(f);                     /* f_sync: the record is on the card before the step it guards */
    if (!rc) rc = rc2;
    if (rc) (void)rec_drop(r->kind);             /* unreadable anyway (CRC); s_left says to look again */
    return rc;
}

/* true: a complete, valid record of this kind. */
static bool rec_read(uint8_t kind, rec_t *r) {
    static uint8_t b[REC_MAX + 1];
    static char p[PATH_CAP];
    join(p, s_stick, rec_file(kind));
    fsio_file_t *f;
    if (fsio_open_read(p, &f)) return false;
    size_t got = 0;
    int rc = fsio_read(f, b, sizeof b, &got);
    fsio_close(f);
    if (rc || got < 9 + 4 * 2 + 2 * 13 + 4 || got > REC_MAX || memcmp(b, "HLJ2", 4) || b[4] != kind) return false;
    if (crc32(0, b, got - 4) != get32(b + got - 4)) return false;
    size_t n = 5, end = got - 4;
    memset(r, 0, sizeof *r);
    r->kind = kind;
    r->id = get32(b + n); n += 4;
    return get_s(b, end, &n, r->dir, DIR_CAP) && get_s(b, end, &n, r->name, NAME_CAP) &&
           get_s(b, end, &n, r->dir2, DIR_CAP) && get_s(b, end, &n, r->name2, NAME_CAP) &&
           get_id(b, end, &n, &r->a) && get_id(b, end, &n, &r->b) && n == end;
}
static bool rec_exists(uint8_t kind) {
    static char p[PATH_CAP];
    fsio_stat_t st;
    join(p, s_stick, rec_file(kind));
    return fsio_stat(p, &st) == FS_OK;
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

/* Records to finish: only between operations (an open upload's R is its own, not a leftover). */
bool fc_records_left(void) { return s_left && !s_open; }

/* ---- upload ---- */
int fc_begin(const char *dir, const char *longest_name, fc_up_t **out) {
    static char p[PATH_CAP];
    static rec_t rec;
    *out = NULL;
    if (s_open) return FS_EBUSY;
    if (!dir || strlen(dir) >= DIR_CAP || !longest_name) return FS_EINVAL;
    /* Records left by an earlier cut or failed drop: finish them first, and refuse to start another file on top of
     * them (their names would be overwritten). */
    if (fc_records_left() && fc_recover() != FS_OK) return FS_EIO;
    fsio_stat_t st;
    if (!is_folder(dir)) return FS_ENOENT;
    /* the temp, the parked old file, the final name, and recovery's rename of the old file back */
    size_t m = name_slots(longest_name), need[] = { 1, 1, m, m };
    int rc = make_room(dir, need, 4);
    if (rc) { LOGW("begin: room %d", rc); return rc; }
    fc_up_t *u = calloc(1, sizeof *u);
    if (!u) return FS_EIO;
    u->epoch = s_epoch;
    snprintf(u->dir, sizeof u->dir, "%s", dir);
    rc = FS_EIO;
    for (int i = 0; i < 8; i++) {
        u->id = new_id();
        reserved(p, u->dir, u->id, "NEW");
        if (fsio_stat(p, &st) == FS_OK) continue;                 /* a stray of the same id: pick another */
        reserved(p, u->dir, u->id, "OLD");
        if (fsio_stat(p, &st) == FS_OK) continue;
        memset(&rec, 0, sizeof rec);
        rec.kind = REC_R; rec.id = u->id;
        snprintf(rec.dir, sizeof rec.dir, "%s", u->dir);
        if ((rc = rec_write(&rec)) != FS_OK) break;               /* R before the temp: no temp without a record */
        reserved(p, u->dir, u->id, "NEW");
        rc = fsio_create(p, true, &u->f);
        if (rc) { (void)fc_recover(); break; }   /* a failed step may still land (FatFs's window): the card decides */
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
    static char p[PATH_CAP];
    if (!u || u->f) return FS_EINVAL;
    reserved(p, u->dir, u->id, "NEW");
    return fsio_open_read(p, f);
}

static bool live(const fc_up_t *u) { return u == s_open && u->epoch == s_epoch; }
static void up_end(fc_up_t *u) {
    if (s_open == u) s_open = NULL;
    free(u);
}

void fc_abort(fc_up_t *u) {
    static char p[PATH_CAP];
    if (!u) return;
    if (u->f) { fsio_close(u->f); u->f = NULL; }
    if (!live(u)) { up_end(u); return; }         /* a mount-time recovery already removed what it had made */
    reserved(p, u->dir, u->id, "NEW");
    int rc = fsio_unlink(p);                     /* the temp never had another name: its chain is its own */
    if ((rc == FS_OK || rc == FS_ENOENT) && rec_drop(REC_R) == FS_OK) s_left = false;   /* else R stays for recovery */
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

/* Recovery of one commit (record C): folder, id, final name, the identities of the new file (a) and of the old one
 * (b). States and the decision for each are the cut-point table in design.md. The rules that keep it safe:
 *  - an entry is only ever unlinked (chain freed) when no other entry has the same first cluster; a duplicate entry
 *    is dropped with fsio_forget, which leaves the chain to the entry that stays;
 *  - before the new file has the name (T still exists and N is not a copy of it) the commit is rolled back (the old
 *    file gets its name back, the temp goes); once the rename of T has written N, it is rolled forward (the .OLD
 *    goes). Which file N is, is read from the identities, not from the cluster alone: an empty file has no cluster
 *    (review-3 I1);
 *  - an entry that does not match the record's identities (a file saved after the record should have gone) is never
 *    touched: the record is stale, and only the stick's own temp of this id is removed. */
static int drop_remnants(const char *dir, const char *keep, const fsio_stat_t *x);
static int recover_commit(const rec_t *c) {
    static char t[PATH_CAP], n[PATH_CAP], o[PATH_CAP];
    static fsio_stat_t st, sn, so;
    reserved(t, c->dir, c->id, "NEW");
    reserved(o, c->dir, c->id, "OLD");
    if (!join(n, c->dir, c->name)) return FS_OK;                  /* unusable record: nothing to act on */
    bool ht = fsio_stat(t, &st) == FS_OK, ho = fsio_stat(o, &so) == FS_OK;
    if ((ht && !is_obj(&st, &c->a)) || (ho && !is_obj(&so, &c->b))) {
        LOGW("commit record does not match the card: left alone");
        return FS_OK;
    }
    int rc = FS_OK;
    if (ht && (rc = drop_remnants(c->dir, c->name, &st)) != FS_OK) return rc;
    if (ho && (rc = drop_remnants(c->dir, c->name, &so)) != FS_OK) return rc;
    bool hn = fsio_stat(n, &sn) == FS_OK;
    bool n_new = hn && is_obj(&sn, &c->a), n_old = hn && is_obj(&sn, &c->b);
    if (hn && !n_new && !n_old) {
        /* Someone else's file has the name. The temp is ours alone (N is no copy of it): it goes; a parked old file
         * is a design and stays where it is. */
        LOGW("%s is not this commit's file: left alone", n);
        if (!ht) return FS_OK;
        /* T's chain is its own unless the other file under N was written onto it (a host that changed N while a
         * cut had left N and T on one chain): then only T's entry goes. */
        return st.cluster && st.cluster == sn.cluster ? fsio_forget(t) : fsio_unlink(t);
    }
    if (ht && n_new) {
        /* The rename T -> N wrote N's entry, the cut came before T's entry was removed: forward. (New and old both
         * empty with one stamp: either way the name holds the same empty file.) */
        rc = fsio_forget(t);
        if (!rc && ho) rc = n_old ? fsio_forget(o) : fsio_unlink(o);
        return rc;
    }
    if (ht) {
        /* N is not the new file yet: back. The old file (if any) gets its name back. */
        if (ho) rc = n_old ? fsio_forget(o) : fsio_rename(o, n);   /* N, O one file: drop the O entry */
        return rc ? rc : fsio_unlink(t);
    }
    /* T is gone, so the rename T -> N happened: N is the new file, the old one goes. */
    if (ho) {
        if (hn) rc = n_old ? fsio_forget(o) : fsio_unlink(o);
        else LOGW("%s was removed after the commit; the parked old file is left alone", n);   /* not a cut state */
    }
    return rc;
}

/* A torn removal of a long-named entry (FatFs removes the long-name parts front to back, then the short entry; a cut
 * between two sector writes) leaves the short entry alive under its 8.3 alias, on the same chain as the entry the
 * rename had already written. Any entry other than `keep` and the reserved names that is the same object as x (same
 * first cluster, size and stamp) is such a remnant: it is forgotten (never unlinked: the chain belongs to the entry
 * that stays). Only same-size entries are opened, so a big folder costs one listing. */
typedef struct { const char *dir, *keep; const fsio_stat_t *x; char hit[NAME_CAP]; } rem_t;
static bool rem_fn(void *ctx, const char *name, uint64_t size) {
    static char p[PATH_CAP];
    static fsio_stat_t st;
    rem_t *r = ctx;
    if (size != r->x->size || fc_reserved_name(name) || !strcmp(name, r->keep)) return true;
    if (!join(p, r->dir, name) || fsio_stat(p, &st) != FS_OK || st.cluster != r->x->cluster || st.stamp != r->x->stamp)
        return true;
    snprintf(r->hit, sizeof r->hit, "%s", name);
    return false;
}
static int drop_remnants(const char *dir, const char *keep, const fsio_stat_t *x) {
    static rem_t r;
    static char p[PATH_CAP];
    if (!x->cluster) return FS_OK;
    for (int i = 0; i < 4; i++) {
        memset(&r, 0, sizeof r);
        r.dir = dir; r.keep = keep; r.x = x;
        int rc = fsio_list(dir, rem_fn, &r);
        if (rc) return rc == FS_ENOENT ? FS_OK : rc;
        if (!r.hit[0]) return FS_OK;
        if (!join(p, dir, r.hit) || (rc = fsio_forget(p)) != FS_OK) return rc;
        LOGW("dropped a torn entry %s", r.hit);
    }
    return FS_EIO;
}

/* Recovery of one directory change (record M): source S = dir/name, destination D = dir2/name2, the object's identity
 * a. f_rename registers D first and removes S second; for a folder moved to another parent it rewrites the folder's
 * ".." in between. So a cut leaves S only (nothing happened), S and D on one chain (forget S: the chain stays with D),
 * or D only; and a moved folder's ".." is made to point at D's parent. A case-only change (b.flags ID_VIA) goes
 * S -> V (~HLxxxxx.MOV, this record's id) -> D and is always finished forward once V exists. Entries that are not
 * the recorded object are never touched. Idempotent. */
enum { ID_VIA = 0x80 };
static int recover_move(const rec_t *m) {
    static char s[PATH_CAP], d[PATH_CAP], v[PATH_CAP], real[NAME_CAP];
    static fsio_stat_t ss, sd, sv;
    if (!join(s, m->dir, m->name) || !join(d, m->dir2, m->name2)) return FS_OK;
    bool hs = fsio_stat(s, &ss) == FS_OK && is_obj(&ss, &m->a);
    int rc = FS_OK;
    if (m->b.flags & ID_VIA) {
        reserved(v, m->dir, m->id, "MOV");
        if (fsio_stat(v, &sv) != FS_OK || !is_obj(&sv, &m->a)) return FS_OK;   /* not begun, or done */
        /* S and D are one name in two spellings: the entry under it is the old spelling (step 1 cut: S and V on one
         * chain) or the new one (step 2 cut: V and D on one chain). */
        if (hs) {
            if ((rc = fsio_real_name(s, real, sizeof real)) != FS_OK) return rc;
            if (!strcmp(real, m->name2)) return fsio_forget(v);
            if ((rc = fsio_forget(s)) != FS_OK) return rc;
        }
        return fsio_rename(v, d);
    }
    bool hd = fsio_stat(d, &sd) == FS_OK && is_obj(&sd, &m->a);
    if (hs && hd && (rc = fsio_forget(s)) != FS_OK) return rc;
    if (hd && (m->a.flags & ID_DIR) && strcasecmp(m->dir, m->dir2)) rc = fsio_set_dotdot(d, m->dir2);
    return rc;
}

/* ---- the one journaled primitive for every change of a directory entry's name or folder ---- */
static int relink_journaled(const char *sdir, const char *sname, const char *ddir, const char *dname, bool via) {
    static char s[PATH_CAP], d[PATH_CAP], v[PATH_CAP];
    static rec_t m;
    static fsio_stat_t st;
    if (!join(s, sdir, sname) || !join(d, ddir, dname) || strlen(sdir) >= DIR_CAP || strlen(ddir) >= DIR_CAP ||
        strlen(sname) >= NAME_CAP || strlen(dname) >= NAME_CAP) return FS_EINVAL;
    int rc = fsio_stat(s, &st);
    if (rc) return rc;
    if (!is_folder(ddir)) return FS_ENOENT;
    size_t need[] = { 1, name_slots(dname) };    /* [the reserved step name,] the new name */
    if ((rc = make_room(ddir, via ? need : need + 1, via ? 2 : 1)) != FS_OK) return rc;   /* no growth in f_rename */
    memset(&m, 0, sizeof m);
    m.kind = REC_M; m.id = new_id();
    snprintf(m.dir, sizeof m.dir, "%s", sdir); snprintf(m.name, sizeof m.name, "%s", sname);
    snprintf(m.dir2, sizeof m.dir2, "%s", ddir); snprintf(m.name2, sizeof m.name2, "%s", dname);
    m.a = ident_of(&st);
    if (via) m.b.flags = ID_VIA;
    reserved(v, sdir, m.id, "MOV");
    if ((rc = rec_write(&m)) != FS_OK) return rc;
    rc = via ? fsio_rename(s, v) : fsio_rename(s, d);
    if (!rc && via) rc = fsio_rename(v, d);
    int r2 = recover_move(&m);                   /* a folder's "..", or a rename that stopped half-way on an error */
    if (!rc) rc = r2;
    if (!r2 && rec_drop(REC_M) == FS_OK) s_left = false;
    return rc;
}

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
    if (fsio_stat(d, &sd) == FS_OK) {
        if (strcasecmp(s, d)) return FS_EEXIST;
        if (!strcmp(s, d)) return FS_OK;                          /* nothing to do */
        /* A case-only change in one folder: FatFs sees one object under both spellings, so a cut would leave two
         * entries recovery could not tell apart by name. It goes through a reserved name of this folder. */
        return relink_journaled(sdir, sname, ddir, dname, true);
    }
    return relink_journaled(sdir, sname, ddir, dname, false);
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
    if (fc_path_in_use(path)) return FS_EINUSE;
    const char *leaf = strrchr(path, '/');
    if (fc_reserved_name(leaf ? leaf + 1 : path)) return FS_EINVAL;
    return fsio_unlink(path);
}

/* ---- recovery ---- */
int fc_recover(void) {
    static rec_t c, r, m;
    static char t[PATH_CAP];
    int rc = FS_OK;
    if (rec_exists(REC_G) && (rc = rec_drop(REC_G)) != FS_OK) return rc;   /* the earlier design's: nothing to do */
    if (rec_read(REC_M, &m) && (rc = recover_move(&m)) != FS_OK) return rc;
    bool have_c = rec_read(REC_C, &c);
    if (have_c && (rc = recover_commit(&c)) != FS_OK) return rc;
    if (!have_c && rec_read(REC_R, &r)) {
        /* No valid C: no rename of this upload ever started, so its temp (if it exists) has a chain of its own. With a
         * valid C, recover_commit has decided about T: gone, forgotten, or (the card no longer matches the record,
         * e.g. it was changed in another computer) left alone with every other file (self-attack: test_card_elsewhere
         * found this step unlinking a temp the record had refused to judge). */
        fsio_stat_t st;
        reserved(t, r.dir, r.id, "NEW");
        if (fsio_stat(t, &st) == FS_OK && (rc = fsio_unlink(t)) != FS_OK) return rc;
    }
    /* M, then C before R: R alone is still safe to act on (see above). */
    if ((rc = rec_drop(REC_M)) != FS_OK || (rc = rec_drop(REC_C)) != FS_OK || (rc = rec_drop(REC_R)) != FS_OK) return rc;
    /* The stick's folder is hidden, so machines that list folders do not show it (review-3 minor). Once per
     * recovery, i.e. per mount: the attribute costs one directory write when it changes. */
    fsio_stat_t hs;
    if (fsio_stat(s_stick, &hs) == FS_OK && !hs.hidden) (void)fsio_set_hidden(s_stick, true);
    s_left = false;
    s_epoch++;                                   /* an upload begun before this (a card pulled and put back) is dead */
    s_open = NULL;                               /* its handle is freed by its abort (fc_abort: not live) */
    return FS_OK;
}

int fc_settle(void) { return fc_records_left() ? fc_recover() : FS_OK; }

int fc_commit(fc_up_t *u, const char *name, bool replace, int64_t mtime, bool *replaced) {
    static char t[PATH_CAP], n[PATH_CAP], o[PATH_CAP];
    static rec_t c;
    static fsio_stat_t sn, st;
    if (replaced) *replaced = false;
    if (!u || !name || !*name || strlen(name) >= NAME_CAP) { fc_abort(u); return FS_EINVAL; }
    int rc = fc_close(u);
    if (!rc && !live(u)) rc = FS_EIO;
    if (rc) { fc_abort(u); return rc; }
    reserved(t, u->dir, u->id, "NEW");
    reserved(o, u->dir, u->id, "OLD");
    if (!join(n, u->dir, name)) { fc_abort(u); return FS_EINVAL; }
    /* The name, checked on the volume as it is now: the host is detached and the volume was re-mounted when the disk
     * was claimed, so a file the machine saved a moment ago is seen here (review-2 M3). */
    bool had = fsio_stat(n, &sn) == FS_OK;
    if (had && (sn.is_dir || !replace)) return FS_EEXIST;          /* the upload stays open for another name */
    if (had && sn.read_only) { fc_abort(u); return FS_EROFS; }
    /* Room again for what the commit and its recovery add (the parked old file, the name, the name back): begin made
     * it, and nothing but this upload changes the folder meanwhile; checked all the same, it costs one folder read. */
    size_t m = name_slots(name), need[] = { 1, m, m };
    if ((rc = make_room(u->dir, need, 3)) != FS_OK) { fc_abort(u); return rc; }
    /* The temp's last touches while it is still a temp: its date, and no longer hidden (a rename copies the
     * attributes). A cut here leaves a temp that recovery removes. */
    if (mtime) (void)fsio_set_mtime(t, mtime);
    if ((rc = fsio_set_hidden(t, false)) != FS_OK) { fc_abort(u); return rc; }
    if ((rc = fsio_stat(t, &st)) != FS_OK) { fc_abort(u); return rc; }
    memset(&c, 0, sizeof c);
    c.kind = REC_C; c.id = u->id;
    snprintf(c.dir, sizeof c.dir, "%s", u->dir);
    snprintf(c.name, sizeof c.name, "%s", name);
    c.a = ident_of(&st);                         /* the new file, as it will be under N */
    if (had) c.b = ident_of(&sn);                /* the old file, as it is under N and will be under O */
    if ((rc = rec_write(&c)) != FS_OK) { fc_abort(u); return rc; }
    /* From here an error is never taken at its word: a FatFs call that failed may have left its change in FatFs's
     * window, and the next call writes it out (review-3 test_dirops found "the rename failed" landing after the
     * commit had dropped C). So every error path keeps the records and lets recovery decide from the card. */
    if ((had && (rc = fsio_rename(n, o)) != FS_OK) || (rc = fsio_rename(t, n)) != FS_OK) {
        up_end(u);
        LOGW("commit step failed (%d); recovery decides from the card", rc);
        (void)fc_recover();
        return rc;
    }
    if (had && fsio_unlink(o) != FS_OK) {
        LOGW("old copy not removed; recovery removes it before the host sees the card");
        up_end(u);                                                  /* C stays (s_left): fc_settle unlinks the .OLD */
        if (replaced) *replaced = true;
        return FS_OK;
    }
    up_end(u);
    if (replaced) *replaced = had;
    if (rec_drop(REC_C) == FS_OK && rec_drop(REC_R) == FS_OK) s_left = false;   /* else fc_settle finishes them */
    return FS_OK;
}
