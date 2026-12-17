/* fsio over a POSIX folder, for the host tests that run the protocol and fsops on a temp directory. POSIX rename is
 * atomic and never leaves two names on one file, so the cases fsio_forget exists for do not arise here; the FatFs
 * behaviour is tested by test_fcommit.c on the real FatFs. "cluster" is the inode; a folder never grows (layout 0). */
#include "fsio.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utime.h>
#include "fsops.h"

struct fsio_file { int fd; };
static char s_root[512];

void fsio_set_root(const char *root) { snprintf(s_root, sizeof s_root, "%s", root ? root : ""); }

static bool mk(char *out, size_t sz, const char *p) {
    int n = snprintf(out, sz, "%s%s%s", s_root, p && *p ? "/" : "", p ? p : "");
    return n > 0 && (size_t)n < sz;
}
static int map(int e) {
    switch (e) {
    case ENOENT: case ENOTDIR: return FS_ENOENT;
    case EEXIST: return FS_EEXIST;
    case ENOSPC: return FS_ENOSPC;
    case EACCES: case EPERM: case EROFS: return FS_EROFS;
    case EINVAL: case ENAMETOOLONG: return FS_EINVAL;
    default: return FS_EIO;
    }
}

int fsio_create(const char *path, bool hidden, fsio_file_t **f) {
    (void)hidden;
    char p[1024];
    *f = NULL;
    if (!mk(p, sizeof p, path)) return FS_EINVAL;
    int fd = open(p, O_CREAT | O_EXCL | O_WRONLY, 0664);
    if (fd < 0) return map(errno);
    *f = malloc(sizeof **f);
    (*f)->fd = fd;
    return FS_OK;
}
int fsio_open_read(const char *path, fsio_file_t **f) {
    char p[1024];
    *f = NULL;
    if (!mk(p, sizeof p, path)) return FS_EINVAL;
    int fd = open(p, O_RDONLY);
    if (fd < 0) return map(errno);
    *f = malloc(sizeof **f);
    (*f)->fd = fd;
    return FS_OK;
}
int fsio_write(fsio_file_t *f, const void *buf, size_t n) {
    const char *q = buf;
    while (n) {
        ssize_t r = write(f->fd, q, n);
        if (r < 0) { if (errno == EINTR) continue; return map(errno); }
        if (r == 0) return FS_ENOSPC;
        q += r; n -= (size_t)r;
    }
    return FS_OK;
}
int fsio_read(fsio_file_t *f, void *buf, size_t n, size_t *got) {
    ssize_t r;
    do r = read(f->fd, buf, n); while (r < 0 && errno == EINTR);
    *got = r > 0 ? (size_t)r : 0;
    return r < 0 ? map(errno) : FS_OK;
}
int fsio_close(fsio_file_t *f) {
    if (!f) return FS_EINVAL;
    int r = close(f->fd);
    free(f);
    return r ? FS_EIO : FS_OK;
}
int fsio_stat(const char *path, fsio_stat_t *st) {
    char p[1024];
    memset(st, 0, sizeof *st);
    if (!mk(p, sizeof p, path)) return FS_EINVAL;
    struct stat s;
    if (stat(p, &s)) return map(errno);
    st->is_dir = S_ISDIR(s.st_mode);
    st->size = (uint64_t)s.st_size;
    st->read_only = !(s.st_mode & S_IWUSR);
    st->hidden = true;                   /* no attribute on POSIX: nothing to set */
    st->cluster = !st->is_dir && !s.st_size ? 0 : (uint32_t)s.st_ino;
    st->stamp = (uint32_t)s.st_mtime;
    return FS_OK;
}
int fsio_rename(const char *from, const char *to) {
    char a[1024], b[1024];
    struct stat s;
    if (!mk(a, sizeof a, from) || !mk(b, sizeof b, to)) return FS_EINVAL;
    if (stat(b, &s) == 0) return FS_EEXIST;
    return rename(a, b) ? map(errno) : FS_OK;
}
int fsio_unlink(const char *path) {
    char p[1024];
    if (!mk(p, sizeof p, path)) return FS_EINVAL;
    struct stat s;
    if (stat(p, &s) == 0 && S_ISDIR(s.st_mode)) return rmdir(p) ? map(errno) : FS_OK;   /* f_unlink: empty folders too */
    return unlink(p) ? map(errno) : FS_OK;
}
/* POSIX rename is atomic: the two-entry state fsio_forget exists for never occurs here. */
int fsio_forget(const char *path) { return fsio_unlink(path); }
int fsio_set_hidden(const char *path, bool hidden) { (void)path; (void)hidden; return FS_OK; }
int fsio_set_mtime(const char *path, int64_t t) {
    char p[1024];
    if (!mk(p, sizeof p, path)) return FS_EINVAL;
    struct utimbuf tb = { .actime = (time_t)t, .modtime = (time_t)t };
    return utime(p, &tb) ? map(errno) : FS_OK;
}
int fsio_mkdir(const char *path) {
    char p[1024];
    if (!mk(p, sizeof p, path)) return FS_EINVAL;
    return mkdir(p, 0775) ? map(errno) : FS_OK;
}
int fsio_real_name(const char *path, char *out, size_t sz) {
    char p[1024];
    struct stat s;
    if (!mk(p, sizeof p, path)) return FS_EINVAL;
    if (stat(p, &s)) return map(errno);
    const char *b = strrchr(path, '/');
    snprintf(out, sz, "%s", b ? b + 1 : path);
    return FS_OK;
}
int fsio_list(const char *dir, bool (*fn)(void *ctx, const char *name, uint64_t size), void *ctx) {
    char p[1024];
    if (!mk(p, sizeof p, dir)) return FS_EINVAL;
    DIR *d = opendir(p);
    if (!d) return map(errno);
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char q[1300];
        struct stat s;
        snprintf(q, sizeof q, "%s/%s", p, e->d_name);
        if (stat(q, &s) || S_ISDIR(s.st_mode)) continue;
        if (!fn(ctx, e->d_name, (uint64_t)s.st_size)) break;
    }
    closedir(d);
    return FS_OK;
}
int fsio_dir_layout(const char *dir, uint32_t *nclus, uint8_t **slots, size_t *nslots) {
    (void)dir;
    *nclus = 0; *slots = NULL; *nslots = 0;     /* a POSIX folder never needs room made */
    return FS_OK;
}
int fsio_dir_extend(const char *dir) { (void)dir; return FS_OK; }
int fsio_set_dotdot(const char *dir, const char *parent) { (void)dir; (void)parent; return FS_OK; }
