#pragma once
/* fsio: the few file-system primitives the file commit (fcommit.c) is written against, so the same procedure runs on
 * the real FatFs on the device (main/fsio_ff.c), on the real FatFs over a fault-injecting RAM disk in the host
 * power-cut test (test/host/test_fcommit.c links fsio_ff.c and ESP-IDF's ff.c), and on a POSIX folder in the other
 * host tests (test/host/fsio_posix.c).
 *
 * Paths are relative to the volume root ("EMB/Embf/A.JEF", "" = root), already normalised by the caller.
 * Every call is made with the SD lock held (sdcard_lock in the firmware) and the host detached; none of them sleeps
 * on anything but the card. Results are FS_* codes (fsops.h). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct fsio_file fsio_file_t;

typedef struct {
    bool     is_dir;
    bool     read_only;                 /* FAT AM_RDO: unlink refuses it, so a replace must not start */
    bool     hidden;                    /* FAT AM_HID */
    uint64_t size;
    /* The first cluster of the file's chain (FatFs: FIL.obj.sclust), 0 for an empty file or a folder. Two directory
     * entries with the same non-zero cluster share one chain (a rename cut between its two directory writes, see
     * fcommit.c). POSIX backend: the inode, which plays the same role. */
    uint32_t cluster;                   /* folders too: the folder's own first cluster */
    /* The entry's write date and time (FAT: fdate << 16 | ftime; POSIX: mtime seconds). A rename copies it with the
     * cluster and the size, so (cluster, size, stamp) identifies one object across its renames: what the records
     * check before recovery acts (fcommit.c), and what tells two empty files apart. */
    uint32_t stamp;
} fsio_stat_t;

void fsio_set_root(const char *root);   /* FatFs: drive ("0:"); POSIX: a folder. Copied. */

int  fsio_create(const char *path, bool hidden, fsio_file_t **f);   /* new file only: FS_EEXIST if the name is taken */
int  fsio_open_read(const char *path, fsio_file_t **f);
int  fsio_write(fsio_file_t *f, const void *p, size_t n);   /* all or an error; a full card is FS_ENOSPC */
int  fsio_read(fsio_file_t *f, void *p, size_t n, size_t *got);
/* Closes the file; for a file written to, FatFs f_close runs f_sync first: data, FAT and the directory entry (size,
 * first cluster) are on the card when this returns FS_OK. Always frees f. */
int  fsio_close(fsio_file_t *f);
int  fsio_stat(const char *path, fsio_stat_t *st);          /* FS_ENOENT when absent */
int  fsio_rename(const char *from, const char *to);         /* never replaces: FS_EEXIST when `to` exists */
int  fsio_unlink(const char *path);                         /* removes the entry and frees its chain */
/* Removes the directory entry WITHOUT freeing its cluster chain: the only safe way to drop one of two entries that
 * share a chain (unlink would free the clusters under the surviving one). Files and folders. One sector write: the
 * short entry and its long-name parts in the same sector (fsio_ff.c says why parts elsewhere are left). */
int  fsio_forget(const char *path);
int  fsio_set_hidden(const char *path, bool hidden);
int  fsio_set_mtime(const char *path, int64_t unix_s);
int  fsio_mkdir(const char *path);                          /* FS_EEXIST when it exists */
/* The entry's long name as stored (FatFs f_stat fname), for a path that may be written as its 8.3 alias. */
int  fsio_real_name(const char *path, char *out, size_t sz);
/* Calls fn for each file of a folder (not folders, not "." / ".."), with its name as FatFs reports it (the long name,
 * or the 8.3 name of an entry whose long-name parts are gone) and size; stops when fn returns false. */
int  fsio_list(const char *dir, bool (*fn)(void *ctx, const char *name, uint64_t size), void *ctx);
/* A folder's slot map, read from the card: *nclus = clusters in its chain (0 = a fixed FAT12/16 root, which never
 * grows), slots[i] = 1 for a used 32-byte slot, 0 for a free one (never used, or deleted). *slots is malloc'd. */
int  fsio_dir_layout(const char *dir, uint32_t *nclus, uint8_t **slots, size_t *nslots);
/* Grows a folder by one cluster in an order that is safe at every sector (fcommit.c "room"): a free cluster is
 * zeroed first, then marked end-of-chain, then linked after the folder's last cluster (every FAT copy, first copy
 * first). A cut leaves an unchanged folder (maybe one lost cluster) or a longer folder whose new cluster reads as
 * free slots. FatFs itself links a new folder cluster BEFORE it zeroes it, so it must never be left to grow a folder.
 * FS_ENOSPC: no free cluster, or a fixed FAT12/16 root. POSIX: nothing to do. */
int  fsio_dir_extend(const char *dir);
/* A folder's ".." entry made to point at `parent` (volume-relative, "" = root); idempotent. The last step of moving a
 * folder to another parent, which FatFs writes in the middle of f_rename. POSIX: nothing to do. */
int  fsio_set_dotdot(const char *dir, const char *parent);
