#define _GNU_SOURCE
#include "t.h"
#include "fsio.h"
#include "stick_files.h"
#include "fsops.h"
#include <dirent.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

/* Blocks of 1000 bytes or more can be made to fail (linked with --wrap=malloc,calloc): the upload buffer and the work
 * area are static, so a send must begin, write and commit on a heap that has no such block left. */
static size_t g_fail_min;
void *__real_malloc(size_t n); void *__real_calloc(size_t a, size_t b);
void *__wrap_malloc(size_t n) { return g_fail_min && n >= g_fail_min ? NULL : __real_malloc(n); }
void *__wrap_calloc(size_t a, size_t b) { return g_fail_min && a * b >= g_fail_min ? NULL : __real_calloc(a, b); }

static int locks, unlocks, closes, changes, acts; static uint64_t free_b = 1 << 30;
static uint32_t probes_at_lock, max_probes_per_hold;   /* fs_stat_probes counted per lock hold */
static void lk(void){locks++; probes_at_lock = fs_stat_probes;}
static const char *gap_watch; static int gap_seen; static int exists(const char *rel);
static void ul(void){unlocks++; if (gap_watch && !exists(gap_watch)) gap_seen++; uint32_t d = fs_stat_probes - probes_at_lock; if (d > max_probes_per_hold) max_probes_per_hold = d;} static void cl(void){closes++;} static void ch(void){changes++;} static void ac(void){acts++;}
static uint64_t fb(void){return free_b;} static int64_t nw(void){return 1761800000;}
static const fs_hooks_t H = { lk, ul, cl, ch, ac, fb, nw, NULL, NULL };   /* no gate unless a test adds one */

static char root[256];
static void rm_rf(const char *p) {
    struct stat st;
    if (lstat(p, &st)) return;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(p); struct dirent *e; char c[1024];
        while (d && (e = readdir(d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            snprintf(c, sizeof c, "%s/%s", p, e->d_name); rm_rf(c);
        }
        if (d) closedir(d);
        rmdir(p);
    } else unlink(p);
}
static void fresh(void) {
    if (root[0]) rm_rf(root);
    snprintf(root, sizeof root, "/tmp/fsops-XXXXXX");
    if (!mkdtemp(root)) { perror("mkdtemp"); exit(2); }
    char s[300]; snprintf(s, sizeof s, "%s/.hooploop", root); mkdir(s, 0775);
    fs_init(root, ".hooploop", &H);
    fsio_set_root(root);
}
static void ap(char *o, size_t n, const char *rel) { snprintf(o, n, "%s/%s", root, rel); }
static void mkf(const char *rel, size_t size) {
    char p[1024]; ap(p, sizeof p, rel);
    FILE *f = fopen(p, "wb"); if (!f) { perror(p); exit(2); }
    for (size_t i = 0; i < size; i++) fputc('a' + (int)(i % 26), f);
    fclose(f);
}
static int exists(const char *rel) { char p[1024]; ap(p, sizeof p, rel); struct stat st; return stat(p, &st) == 0; }
static int exists_exact(const char *rel) {
    char p[1024]; ap(p, sizeof p, rel);
    char *slash = strrchr(p, '/'); *slash = 0;
    DIR *d = opendir(p); struct dirent *e; int found = 0;
    while (d && (e = readdir(d))) if (!strcmp(e->d_name, slash + 1)) found = 1;
    if (d) closedir(d);
    return found;
}
static int count_dir(const char *abs, const char *prefix) {
    DIR *d = opendir(abs); struct dirent *e; int n = 0;
    while (d && (e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (!prefix || !strncmp(e->d_name, prefix, strlen(prefix))) n++;
    }
    if (d) closedir(d);
    return n;
}
static int count_tmp(void) { return stick_leftovers(root); }
static long long file_mtime(const char *rel) { char p[1024]; ap(p, sizeof p, rel); struct stat st; return stat(p, &st) ? -1 : (long long)st.st_mtime; }
static long long file_size(const char *rel) { char p[1024]; ap(p, sizeof p, rel); struct stat st; return stat(p, &st) ? -1 : (long long)st.st_size; }

/* ---- brief tests ---- */
static void test_close_before_mutate(void) {
    fresh(); mkf("a.jef", 10);
    closes = changes = acts = 0;
    T_EQ_INT(fs_delete("a.jef", NULL), FS_OK); T_EQ_INT(closes, 1); T_EQ_INT(changes, 1);
    mkf("b.jef", 1); T_EQ_INT(fs_rename("b.jef", "c.jef"), FS_OK); T_EQ_INT(closes, 2);
    T_EQ_INT(fs_mkdir("d"), FS_OK); T_EQ_INT(fs_move("c.jef", "d"), FS_OK); T_EQ_INT(closes, 3);  /* mkdir doesn't close */
    T_CHECK(exists("d/c.jef"));
    T_EQ_INT(acts, 4);                                /* delete, rename, mkdir, move: every mutation stamps */
}
/* The activity hook is optional: a host build without one must still work. */
static void test_activity_hook_optional(void) {
    fresh(); fs_hooks_t h = H; h.activity = NULL;
    fs_init(root, ".hooploop", &h);
    mkf("a.jef", 1);
    T_EQ_INT(fs_delete("a.jef", NULL), FS_OK); T_EQ_INT(fs_mkdir("q"), FS_OK);
}
static void test_upload_abort_leaves_no_file(void) {
    fresh(); fs_upload_t *u; T_EQ_INT(fs_upload_begin("", "x.jef", 100, &u), FS_OK);
    fs_upload_write(u, "hello", 5); fs_upload_abort(u);
    T_CHECK(!exists("x.jef")); T_EQ_INT(count_tmp(), 0);
    T_EQ_INT(fs_upload_begin("", "y.jef", 0, &u), FS_OK); fs_upload_write(u, "z", 1);   /* simulate power loss: no abort */
    fs_recover(); T_EQ_INT(count_tmp(), 0); T_CHECK(!exists("y.jef"));
    fs_upload_abort(u);   /* (test only: release the handle; its temp file is already gone) */
}

/* fs_inflight() is what keeps the refresh task from dropping FatFs's dirty sector window under an open
 * upload (f_mount(NULL) does not sync). It must be exactly 1 for the whole life of an upload and 0 again
 * after it ends, by commit or by abort, and never negative. */
static void test_inflight_counter(void) {
    fresh();
    T_EQ_INT((int)fs_inflight(), 0);
    fs_upload_t *u; char fn[300];
    T_EQ_INT(fs_upload_begin("", "a.jef", 4, &u), FS_OK);
    T_EQ_INT((int)fs_inflight(), 1);
    fs_upload_write(u, "abcd", 4);
    T_EQ_INT((int)fs_inflight(), 1);              /* still one, not one per chunk */
    T_EQ_INT(fs_upload_commit(u, 0, fn, sizeof fn), FS_OK);
    T_EQ_INT((int)fs_inflight(), 0);

    T_EQ_INT(fs_upload_begin("", "b.jef", 1, &u), FS_OK);
    fs_upload_write(u, "x", 1);
    T_EQ_INT((int)fs_inflight(), 1);
    fs_upload_abort(u);
    T_EQ_INT((int)fs_inflight(), 0);

    /* A begin that fails (no space) must not leak a count. */
    free_b = 0;
    T_EQ_INT(fs_upload_begin("", "c.jef", 1, &u), FS_ENOSPC);
    T_EQ_INT((int)fs_inflight(), 0);
    free_b = 1 << 30;

    /* abort(NULL) is a no-op and must not decrement. */
    fs_upload_abort(NULL);
    T_EQ_INT((int)fs_inflight(), 0);

    /* The short mutations bracket themselves and must leave it at 0. */
    T_EQ_INT(fs_mkdir("d"), FS_OK); T_EQ_INT((int)fs_inflight(), 0);
    T_EQ_INT(fs_rename("a.jef", "a2.jef"), FS_OK); T_EQ_INT((int)fs_inflight(), 0);
    T_EQ_INT(fs_delete("a2.jef", NULL), FS_OK); T_EQ_INT((int)fs_inflight(), 0);
}
static void test_upload_conflict_and_space(void) {
    fresh(); mkf("rose.jef", 1); fs_upload_t *u; char fn[300];
    T_EQ_INT(fs_upload_begin("", "rose.jef", 3, &u), FS_OK); fs_upload_write(u, "abc", 3);
    T_EQ_INT(fs_upload_commit(u, 1761800000, fn, sizeof fn), FS_OK); T_EQ_STR(fn, "rose (2).jef");
    T_EQ_INT(file_mtime("rose (2).jef"), 1761800000);
    free_b = 2 << 20; T_EQ_INT(fs_upload_begin("", "big.dst", 2 << 20, &u), FS_ENOSPC);   /* needs 1 MiB headroom */
    free_b = 1 << 30;
}
static void test_upload_odd_names(void) {
    fresh(); fs_upload_t *u; char fn[300];
    T_EQ_INT(fs_upload_begin("", "a:b?.jef", 1, &u), FS_OK); fs_upload_write(u, "x", 1);
    T_EQ_INT(fs_upload_commit(u, 0, fn, sizeof fn), FS_OK); T_EQ_STR(fn, "a：b？.jef");
    char big[300]; memset(big, 'n', 299); big[299] = 0; T_EQ_INT(fs_upload_begin("", big, 1, &u), FS_EINVAL);
    T_EQ_INT(fs_move("", "x"), FS_EINVAL);
}
static void test_move_into_self(void) {
    fresh(); fs_mkdir("p"); fs_mkdir("p/q"); T_EQ_INT(fs_move("p", "p/q"), FS_EINTO_SELF); T_EQ_INT(fs_move("p", "p"), FS_EINTO_SELF);
    /* review-2 Minor: FAT folds case, so "P/q" is inside "p" too (the host's own folders are case-sensitive, which is
     * why this is the case to check here: it must be refused before the target is looked up) */
    T_EQ_INT(fs_move("p", "P/q"), FS_EINTO_SELF); T_EQ_INT(fs_move("p", "P"), FS_EINTO_SELF);
}
static void test_case_only_rename(void) {
    fresh(); mkf("rose.jef", 1); T_EQ_INT(fs_rename("rose.jef", "Rose.jef"), FS_OK); T_CHECK(exists_exact("Rose.jef"));
}

/* ---- extra coverage ---- */
static void test_upload_chunks_and_date(void) {
    fresh(); fs_upload_t *u; char fn[300];
    static unsigned char buf[40000];
    for (size_t i = 0; i < sizeof buf; i++) buf[i] = (unsigned char)(i * 7);
    locks = unlocks = closes = changes = 0;
    T_EQ_INT(fs_upload_begin("", "big.jef", sizeof buf, &u), FS_OK);
    int l0 = locks;
    for (size_t off = 0; off < sizeof buf; off += 1000) T_EQ_INT(fs_upload_write(u, buf + off, 1000), FS_OK);
    T_EQ_INT(locks - l0, (int)(sizeof buf / FS_CHUNK));   /* the full chunks are written, the rest is still buffered */
    T_EQ_INT(closes, 0); T_EQ_INT(changes, 0);       /* temp writes never close catalog files */
    T_EQ_INT(fs_upload_commit(u, 0, fn, sizeof fn), FS_OK); T_EQ_STR(fn, "big.jef");
    T_EQ_INT(closes, 1); T_EQ_INT(changes, 1); T_EQ_INT(locks, unlocks);
    T_EQ_INT(file_size("big.jef"), (long long)sizeof buf);
    T_EQ_INT(file_mtime("big.jef"), 1761800000);     /* mtime 0 = upload time (hooks->now) */
    char p[1024]; ap(p, sizeof p, "big.jef");
    FILE *f = fopen(p, "rb"); static unsigned char back[40000];
    T_EQ_INT(f ? fread(back, 1, sizeof back, f) : 0, sizeof back); if (f) fclose(f);
    T_CHECK(!memcmp(back, buf, sizeof buf));
    T_EQ_INT(count_tmp(), 0);
}
static void test_upload_without_big_blocks(void) {
    fresh(); fs_upload_t *u, *u2; char fn[300];
    static unsigned char buf[20000];
    for (size_t i = 0; i < sizeof buf; i++) buf[i] = (unsigned char)(i * 3);
    g_fail_min = 1000;                                       /* no heap block of 1 KB or more exists */
    for (int round = 0; round < 3; round++) {               /* the static areas are handed back every time */
        T_EQ_INT(fs_mkdir("A"), FS_OK);
        T_EQ_INT(fs_upload_begin("A", "x.jef", sizeof buf, &u), FS_OK);
        T_EQ_INT(fs_upload_write(u, buf, sizeof buf), FS_OK);
        T_EQ_INT(fs_upload_commit(u, 0, fn, sizeof fn), FS_OK);
        T_EQ_INT(fs_delete("A", NULL), FS_OK);
    }
    /* a second upload while one is open (not reachable through the claim) falls back to the heap and fails cleanly */
    T_EQ_INT(fs_mkdir("B"), FS_OK);
    T_EQ_INT(fs_upload_begin("B", "y.jef", 10, &u), FS_OK);
    T_EQ_INT(fs_upload_begin("B", "z.jef", 10, &u2), FS_EIO);
    fs_upload_abort(u);
    g_fail_min = 0;
    T_EQ_INT(count_tmp(), 0);
}
static void test_upload_commit_replace(void) {
    fresh(); fs_upload_t *u; bool rep = true;
    mkf("rose.jef", 10);
    locks = unlocks = closes = changes = 0;
    T_EQ_INT(fs_upload_begin("", "rose.jef", 5, &u), FS_OK);
    T_EQ_INT(fs_upload_write(u, "hello", 5), FS_OK);
    gap_watch = "rose.jef"; gap_seen = 0;
    T_EQ_INT(fs_upload_commit_replace(u, 1700000000, &rep), FS_OK);
    gap_watch = NULL;
    T_CHECK(rep); T_EQ_INT(gap_seen, 0);            /* delete + rename in one lock hold: never seen missing */
    T_EQ_INT(file_size("rose.jef"), 5); T_EQ_INT(file_mtime("rose.jef"), 1700000000);
    T_EQ_INT(closes, 1); T_EQ_INT(changes, 1); T_EQ_INT(locks, unlocks);
    T_EQ_INT(count_dir(root, "rose"), 1); T_EQ_INT(count_tmp(), 0);   /* no "rose (2).jef" */
    /* a new name: created, not replaced; mtime 0 = now */
    T_EQ_INT(fs_upload_begin("", "new.jef", 0, &u), FS_OK);
    T_EQ_INT(fs_upload_commit_replace(u, 0, &rep), FS_OK);
    T_CHECK(!rep); T_EQ_INT(file_size("new.jef"), 0); T_EQ_INT(file_mtime("new.jef"), 1761800000);
    /* a folder of that name is never replaced */
    T_EQ_INT(fs_mkdir("dir.jef"), FS_OK); mkf("dir.jef/in.jef", 3);
    T_EQ_INT(fs_upload_begin("", "dir.jef", 1, &u), FS_OK); fs_upload_write(u, "x", 1);
    closes = 0;
    T_EQ_INT(fs_upload_commit_replace(u, 0, NULL), FS_EEXIST);
    T_CHECK(exists("dir.jef/in.jef")); T_EQ_INT(count_tmp(), 0);
    /* a dead upload reports its error and cleans up */
    T_EQ_INT(fs_upload_commit_replace(NULL, 0, &rep), FS_EINVAL);
}
static void test_upload_into_folder_and_missing(void) {
    fresh(); fs_upload_t *u; char fn[300];
    T_EQ_INT(fs_mkdir("EMB"), FS_OK);
    T_EQ_INT(fs_upload_begin("EMB", "a.jef", 1, &u), FS_OK); fs_upload_write(u, "x", 1);
    T_EQ_INT(fs_upload_commit(u, 0, fn, sizeof fn), FS_OK); T_CHECK(exists("EMB/a.jef"));
    T_EQ_INT(fs_upload_begin("nope", "a.jef", 1, &u), FS_ENOENT);
    T_EQ_INT(fs_upload_begin("../x", "a.jef", 1, &u), FS_EINVAL);
    T_EQ_INT(fs_upload_begin("", ".silbap", 1, &u), FS_EINVAL);
    free_b = 512 * 1024; T_EQ_INT(fs_upload_begin("", "u.jef", 0, &u), FS_ENOSPC);   /* unknown size: still 1 MiB headroom */
    free_b = 1 << 30;
}
static void test_conflict_many_and_cleanup_keeps(void) {
    fresh(); fs_upload_t *u; char fn[300];
    mkf("r.jef", 1); mkf("r (2).jef", 1); mkf("r (3).jef", 1);
    T_EQ_INT(fs_upload_begin("", "r.jef", 1, &u), FS_OK); fs_upload_write(u, "x", 1);
    T_EQ_INT(fs_upload_commit(u, 0, fn, sizeof fn), FS_OK); T_EQ_STR(fn, "r (4).jef");
    fs_upload_t *u2;
    T_EQ_INT(fs_upload_begin("", "s.jef", 0, &u), FS_OK);
    T_EQ_INT(fs_upload_begin("", "t.jef", 0, &u2), FS_EBUSY);   /* one upload at a time (fcommit) */
    T_EQ_INT(count_tmp(), 1);                                  /* its temp: no record */
    fs_recover(); T_EQ_INT(count_tmp(), 0); T_CHECK(!exists("s.jef"));   /* a power cut: the next mount cleans up */
    fs_upload_abort(u);                                        /* the stale handle: nothing left to remove */
}
static void test_conflict_probe_holds(void) {
    fresh(); fs_upload_t *u; char fn[300];
    mkf("rose.jef", 1);
    for (int k = 2; k <= 40; k++) { char n[64]; snprintf(n, sizeof n, "rose (%d).jef", k); mkf(n, 1); }   /* 40 names taken */
    T_EQ_INT(fs_upload_begin("", "rose.jef", 1, &u), FS_OK); fs_upload_write(u, "x", 1);
    uint32_t p0 = fs_stat_probes; max_probes_per_hold = 0; closes = 0;
    T_EQ_INT(fs_upload_commit(u, 0, fn, sizeof fn), FS_OK); T_EQ_STR(fn, "rose (41).jef");
    T_CHECK(fs_stat_probes - p0 >= 41);                /* the search really probed */
    T_CHECK(max_probes_per_hold <= 16);                /* USB reads get the card back at least every 16 probes */
    T_EQ_INT(closes, 1); T_EQ_INT(locks, unlocks);
    T_CHECK(exists("rose (41).jef")); T_EQ_INT(count_tmp(), 0);
}
static void test_rename_collision_keeps_both(void) {
    fresh(); mkf("a.jef", 1); mkf("A.jef", 2);         /* case-sensitive host: two entries */
    T_EQ_INT(fs_rename("a.jef", "A.jef"), FS_EEXIST);
    T_EQ_INT(file_size("a.jef"), 1); T_EQ_INT(file_size("A.jef"), 2);
    T_EQ_INT(count_dir(root, ".silbap-mv"), 0);        /* no temp names left in the folder */
}
static void test_rename_move_errors(void) {
    fresh(); mkf("a.jef", 1); mkf("b.jef", 1); fs_mkdir("d"); mkf("d/a.jef", 1);
    closes = changes = 0;
    T_EQ_INT(fs_rename("a.jef", "b.jef"), FS_EEXIST); T_CHECK(exists("a.jef"));
    T_EQ_INT(fs_move("a.jef", "d"), FS_EEXIST); T_CHECK(exists("a.jef"));
    T_EQ_INT(fs_rename("zz.jef", "y.jef"), FS_ENOENT);
    T_EQ_INT(fs_move("a.jef", "nope"), FS_ENOENT);
    T_EQ_INT(fs_move("a.jef", "b.jef"), FS_ENOENT);   /* destination is not a folder */
    T_EQ_INT(fs_rename("a.jef", "..."), FS_EINVAL);
    T_EQ_INT(fs_rename("", "x"), FS_EINVAL);
    T_EQ_INT(fs_delete("", NULL), FS_EINVAL);
    T_EQ_INT(fs_delete("nope", NULL), FS_ENOENT);
    T_EQ_INT(changes, 0);                              /* nothing changed */
    T_EQ_INT(fs_rename("a.jef", "a.jef"), FS_OK);      /* same name: nothing to do */
    T_EQ_INT(fs_move("a.jef", ""), FS_OK);             /* already there */
    T_EQ_INT(changes, 0);
    T_EQ_INT(fs_rename("a.jef", "x:y.jef"), FS_OK); T_CHECK(exists("x：y.jef"));
    T_EQ_INT(fs_mkdir("d"), FS_EEXIST); T_EQ_INT(fs_mkdir("q/r"), FS_ENOENT);
    T_EQ_INT(fs_mkdir("n?"), FS_OK); T_CHECK(exists("n？"));
    T_EQ_INT(fs_move("d", "n？"), FS_OK); T_CHECK(exists("n？/d/a.jef"));
    T_EQ_INT(fs_rename("n？/d", "e"), FS_OK); T_CHECK(exists("n？/e/a.jef"));
    T_EQ_INT(locks, unlocks);
}
static void test_folder_delete_counts(void) {
    fresh(); fs_mkdir("f"); fs_mkdir("f/g"); fs_mkdir("f/g/h"); fs_mkdir("f/empty");
    for (int i = 0; i < 40; i++) { char n[64]; snprintf(n, sizeof n, "f/%02d.jef", i); mkf(n, 3); }
    mkf("f/g/1.jef", 1); mkf("f/g/h/2.jef", 1); mkf("f/g/h/3.jef", 1); mkf("keep.jef", 1);
    uint32_t n = 0; changes = 0;
    T_EQ_INT(fs_delete("f", &n), FS_OK); T_EQ_INT(n, 43); T_CHECK(!exists("f")); T_CHECK(exists("keep.jef"));
    T_EQ_INT(changes, 1); T_EQ_INT(locks, unlocks);
}


/* ---- the disk-ownership gate (fs_claim / fs_release, disk_gate.h) ----
 * The fake models the host link: depth > 0 means the host is detached and this writer owns the disk. Every lock taken
 * while the gate is active must happen inside a claim; every claim must be released, also when an upload dies. */
static int g_depth, g_detaches, g_claims, g_releases, g_unclaimed_locks, g_busy_rc;
static int g_on;
static void glk(void){ lk(); if (g_on && g_depth == 0) g_unclaimed_locks++; }
static int gclaim(void){ g_claims++; if (g_busy_rc) return g_busy_rc; if (g_depth++ == 0) g_detaches++; return FS_OK; }
static void grelease(void){ g_releases++; if (g_depth > 0) g_depth--; }
static void gate_on(int busy_rc) {
    fresh();
    fs_hooks_t h = H; h.lock = glk; h.claim = gclaim; h.release = grelease;
    fs_init(root, ".hooploop", &h);
    g_depth = g_detaches = g_claims = g_releases = g_unclaimed_locks = 0; g_busy_rc = busy_rc; g_on = 1;
}
static void gate_check_balanced(void) {
    T_EQ_INT(g_depth, 0);                         /* the host is attached again */
    T_EQ_INT(g_claims, g_releases);
    T_EQ_INT(g_unclaimed_locks, 0);               /* no card access outside a claim */
    T_EQ_INT((int)fs_inflight(), 0);
}
static void test_gate_every_mutation_detaches(void) {
    gate_on(0);
    mkf("a.jef", 3);
    T_EQ_INT(fs_mkdir("d"), FS_OK);
    T_EQ_INT(fs_rename("a.jef", "b.jef"), FS_OK);
    T_EQ_INT(fs_move("b.jef", "d"), FS_OK);
    T_EQ_INT(fs_delete("d", NULL), FS_OK);
    fs_upload_t *u; T_EQ_INT(fs_upload_begin("", "x.jef", 5, &u), FS_OK);
    T_EQ_INT(g_depth, 1);                         /* detached for the whole upload, not per chunk */
    T_EQ_INT(fs_upload_write(u, "hello", 5), FS_OK);
    char fn[64]; T_EQ_INT(fs_upload_commit(u, 0, fn, sizeof fn), FS_OK);
    T_EQ_INT(g_detaches, 5);                      /* one detach per operation */
    gate_check_balanced();
    T_CHECK(exists("x.jef"));
    g_on = 0;
}
/* Refused while the host writes: nothing on the card changes, nothing is locked, nothing to release. */
static void test_gate_busy_touches_nothing(void) {
    gate_on(FS_EBUSY_HOST);
    mkf("a.jef", 3);
    int l0 = locks;
    T_EQ_INT(fs_mkdir("d"), FS_EBUSY_HOST);
    T_EQ_INT(fs_rename("a.jef", "b.jef"), FS_EBUSY_HOST);
    T_EQ_INT(fs_move("a.jef", ""), FS_EBUSY_HOST);
    uint32_t n = 99; T_EQ_INT(fs_delete("a.jef", &n), FS_EBUSY_HOST); T_EQ_INT((int)n, 0);
    fs_upload_t *u = (fs_upload_t *)1; T_EQ_INT(fs_upload_begin("", "x.jef", 5, &u), FS_EBUSY_HOST); T_CHECK(u == NULL);
    T_EQ_INT(locks, l0);
    T_CHECK(exists("a.jef")); T_CHECK(!exists("d")); T_CHECK(!exists("x.jef")); T_EQ_INT(count_tmp(), 0);
    T_EQ_INT(g_releases, 0);
    T_EQ_INT((int)fs_inflight(), 0);
    g_on = 0;
}
/* An upload that dies midway (aborted, or its commit fails) re-attaches the host and leaves no partial file:
 * the bytes only ever lived in the stick's own temp file, which is gone. */
/* review-2 I9: a card that refuses writes (locked, write-protected, worn out) is found by the mount's write probe and
 * every change answers FS_EROFS (READ_ONLY to the app), before the host is detached for nothing. */
static void test_read_only_volume(void) {
    fresh();
    T_EQ_INT(fs_probe_writable(), FS_OK);                         /* a writable folder: the probe leaves nothing */
    T_EQ_INT(count_tmp(), 0); T_EQ_INT(count_dir(root, NULL), 1);  /* only .hooploop */
    char p[600]; snprintf(p, sizeof p, "%s/.hooploop", root);
    chmod(p, 0555);                                               /* the stick's folder refuses the probe's file */
    T_EQ_INT(fs_probe_writable(), FS_EROFS);
    chmod(p, 0775);
    fs_upload_t *u;
    T_EQ_INT(fs_upload_begin("", "x.jef", 1, &u), FS_EROFS);
    T_EQ_INT(fs_mkdir("d"), FS_EROFS); T_EQ_INT(fs_delete("x.jef", NULL), FS_EROFS);
    T_EQ_INT(fs_probe_writable(), FS_OK);                         /* the next mount finds it writable again */
    T_EQ_INT(fs_mkdir("d"), FS_OK);
}
static void test_gate_aborted_upload_reattaches(void) {
    gate_on(0);
    fs_upload_t *u; T_EQ_INT(fs_upload_begin("", "x.jef", 100, &u), FS_OK);
    fs_upload_write(u, "half", 4);
    fs_upload_abort(u);
    gate_check_balanced(); T_CHECK(!exists("x.jef")); T_EQ_INT(count_tmp(), 0);
    T_EQ_INT(fs_mkdir("d"), FS_OK);
    T_EQ_INT(fs_upload_begin("d", "y.jef", 100, &u), FS_OK);
    fs_upload_write(u, "half", 4);
    T_EQ_INT(fs_mkdir("d/y.jef"), FS_OK);           /* a folder takes the name before the commit */
    T_EQ_INT(fs_upload_commit_replace(u, 0, NULL), FS_EEXIST);
    gate_check_balanced(); T_CHECK(exists("d/y.jef")); T_EQ_INT(count_tmp(), 0);
    g_on = 0;
}
/* A caller may hold one detach across several steps (WebDAV MOVE = move + rename); the steps nest. */
static void test_gate_nested_claim(void) {
    gate_on(0);
    mkf("a.jef", 1); T_EQ_INT(fs_mkdir("d"), FS_OK);
    int d0 = g_detaches;
    T_EQ_INT(fs_claim(), FS_OK);
    T_EQ_INT(fs_move("a.jef", "d"), FS_OK);
    T_EQ_INT(fs_rename("d/a.jef", "b.jef"), FS_OK);
    T_EQ_INT(g_depth, 1);
    fs_release();
    T_EQ_INT(g_detaches - d0, 1);
    gate_check_balanced(); T_CHECK(exists("d/b.jef"));
    g_on = 0;
}

int main(void) {
    T_RUN(test_close_before_mutate);
    T_RUN(test_upload_without_big_blocks);
    T_RUN(test_gate_every_mutation_detaches);
    T_RUN(test_gate_busy_touches_nothing);
    T_RUN(test_gate_aborted_upload_reattaches);
    T_RUN(test_gate_nested_claim);
    T_RUN(test_activity_hook_optional);
    T_RUN(test_upload_abort_leaves_no_file);
    T_RUN(test_inflight_counter);
    T_RUN(test_upload_conflict_and_space);
    T_RUN(test_upload_odd_names);
    T_RUN(test_move_into_self);
    T_RUN(test_case_only_rename);
    T_RUN(test_upload_chunks_and_date);
    T_RUN(test_upload_into_folder_and_missing);
    T_RUN(test_upload_commit_replace);
    T_RUN(test_conflict_many_and_cleanup_keeps);
    T_RUN(test_conflict_probe_holds);
    T_RUN(test_rename_collision_keeps_both);
    T_RUN(test_rename_move_errors);
    T_RUN(test_folder_delete_counts);
    T_RUN(test_read_only_volume);
    if (root[0]) rm_rf(root);
    T_DONE();
}
