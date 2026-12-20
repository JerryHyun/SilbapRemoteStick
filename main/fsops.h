#pragma once
/* fsops: the single gate through which the web API and WebDAV change the SD card.
 * Every delete, overwrite, rename and move runs as: lock -> close_catalog_files -> change -> unlock -> changed,
 * so the USB side never reads through a stale open file (catalog ops.c re-stats on the next read and serves
 * zeros + cat_stale_flag when the file changed). Uploads stream into a hidden temp in the target folder
 * (fcommit.h) in FS_CHUNK chunks, each chunk written under the lock (never held across a network receive), then are
 * committed by fcommit's procedure.
 * All rel paths are wc_norm_path output (relative to root, "" = root); they are re-checked here. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "fsops_hooks.h"
enum { FS_OK = 0, FS_EEXIST = -1, FS_ENOENT = -2, FS_ENOSPC = -3, FS_EINVAL = -4, FS_EIO = -5, FS_EINTO_SELF = -6,
       FS_EBUSY_HOST = -7,   /* disk gate: the machine/PC wrote within the quiet window; nothing was touched, retry later */
       FS_EBUSY = -8,        /* disk gate: the dongle itself is busy (remount, a streamed read); nothing was touched */
       FS_EBUSY_WRITER = -9, /* disk gate: another writer (web vs app) holds the disk; nothing was touched */
       FS_EROFS = -10,       /* the entry is read-only (FAT AM_RDO) or the volume refuses writes */
       FS_EINUSE = -11 };    /* the folder an open send writes into, or one above it: not moved or removed (review-3 I5) */
/* Every mutation below first claims the disk through hooks->claim (the disk-ownership gate, disk_gate.h): the host
 * is detached for the whole operation (an upload: from begin to commit/abort) and re-attached by the matching
 * release, so the machine never sees a half-made change and FatFs never writes a FAT the machine has cached.
 * fs_claim/fs_release let a caller hold one detach across several operations (WebDAV MOVE/COPY); they nest. */
int  fs_claim(void);
void fs_release(void);
#define FS_CHUNK      (8 * 1024)         /* one SD write under the lock (8 KiB: the buffer is static RAM, see design.md "RAM budget") */
#define FS_HEADROOM   (1024 * 1024)      /* uploads keep this much free space */
#define FS_MAX_CONFLICT 999              /* "name (999).ext" is the last try */
/* root: mount point ("/sd") for the POSIX steps; stick_rel: the stick's folder relative to the volume (".hooploop"),
 * made at mount (hidden; the write probe lives there). The file-commit steps go through fsio (fsio.h), whose root the caller sets with
 * fsio_set_root (firmware: the FatFs drive, at every mount). Strings are copied. */
void fs_init(const char *root, const char *stick_rel, const fs_hooks_t *h);
/* Creates rel; its last segment passes wc_sd_safe_name first. FS_EEXIST if it exists, FS_ENOENT without a parent.
 * Does not close catalog files (nothing the disk serves is touched) but does request a refresh. */
int  fs_mkdir(const char *rel);
/* Renames rel inside its folder. new_name passes wc_sd_safe_name first (FS_EINVAL if rejected). FS_EEXIST if the
 * name is taken by another entry, FS_EBUSY for the open upload's folder or one above it. One f_rename
 * (fcommit.h fc_relink), whole under the metadata journal, a case-only change ("rose.jef" -> "Rose.jef") too. */
int  fs_rename(const char *rel, const char *new_name);
/* Moves rel into dst_dir_rel under the same name. FS_EINTO_SELF if dst is rel or inside it, FS_EEXIST if the
 * name is taken there, FS_ENOENT if rel or the folder is missing (or dst is not a folder). Moving to the folder
 * rel is already in is a no-op. */
int  fs_move(const char *rel, const char *dst_dir_rel);
/* Deletes a file or a whole folder (bottom-up, one lock section per entry). removed_files (may be NULL) gets the
 * number of files deleted, also on a partial failure. No trash. */
int  fs_delete(const char *rel, uint32_t *removed_files);
/* Upload: begin -> write* -> commit | abort. size_hint from Content-Length (0 = unknown). begin checks the name
 * (FS_EINVAL), the folder (FS_ENOENT) and space: FS_ENOSPC when size_hint > free - 1 MiB (or free < 1 MiB). */
/* The space check calls hooks->free_bytes under the lock. In the firmware that is f_getfree, which counts the
 * whole FAT when FSINFO has no valid count and refresh_prepare_sd's boot warm-up failed: the first upload then
 * holds the lock for that scan (FatFs keeps the count afterwards). */
typedef struct fs_upload fs_upload_t;
int  fs_upload_begin(const char *dir_rel, const char *name, uint64_t size_hint, fs_upload_t **out);
/* Buffers to FS_CHUNK, writes each chunk under lock. After it returns an error the upload is dead: the caller must
 * call fs_upload_abort (commit would also clean up, but returns that error). */
int  fs_upload_write(fs_upload_t *u, const void *data, size_t len);
/* Finishes the upload: finds the first free name ("rose (2).jef" on a conflict, up to "(999)", else FS_EEXIST)
 * probing at most 16 names per lock hold, then fc_commit in one lock hold, then changed. mtime 0 = hooks->now(). final_name gets the name used. Always consumes u: on failure the
 * temp file is removed. */
int  fs_upload_commit(fs_upload_t *u, int64_t mtime, char *final_name, size_t fn_sz);
/* App send with "replace": finishes the upload under the name given to begin, replacing a file of that name (also
 * one that differs only in case). One lock hold runs fcommit's replace (old file aside in the same folder, new file
 * into place, old copy removed; a cut anywhere is finished or rolled back by fs_recover). FS_EROFS for a read-only
 * file. FS_EEXIST when a folder has that name. *replaced (may be NULL) says
 * whether a file was replaced. mtime 0 = hooks->now(). Always consumes u: on failure the temp file is removed. */
int  fs_upload_commit_replace(fs_upload_t *u, int64_t mtime, bool *replaced);
/* App send with "fail if exists": finishes under the name given to begin, or FS_EEXIST (temp removed) when that name
 * exists on the volume at commit time (the host is detached, so this is the volume the machine left). */
int  fs_upload_commit_new(fs_upload_t *u, int64_t mtime);
void fs_upload_abort(fs_upload_t *u);    /* closes and removes the temp file; NULL is fine */
/* Writes what is buffered and closes the temp file (commit does it too; calling it first is allowed once). */
int  fs_upload_close(fs_upload_t *u);
/* After fs_upload_close: reads the temp file back from the card in FS_CHUNK pieces (one lock hold each), passing
 * every piece to fn, and gives its size. The bytes as stored, not as received: a card that stores wrong bytes is
 * caught before the rename (review I1). */
int  fs_upload_read_back(fs_upload_t *u, void (*fn)(void *ctx, const uint8_t *p, size_t n), void *ctx, uint64_t *size);
/* How many web operations currently hold the volume open: an upload between begin and commit/abort, a delete,
 * rename, move or mkdir between its first and last step, or a WebDAV GET streaming an open FIL (enter/leave).
 * A coherency re-mount drops the FATFS object without flushing it, so it must never run while this is non-zero. */
uint32_t fs_inflight(void);
/* WebDAV GET: brackets the whole stream (open -> close), so a re-mount cannot invalidate the FIL mid-body. */
void fs_inflight_enter(void);
void fs_inflight_leave(void);
extern uint32_t fs_stat_probes;          /* diagnostics/tests: name probes made by fs_upload_commit */
/* At every mount, before the host sees the volume: finishes or rolls back a commit a power cut, a link loss or a
 * card pull interrupted (fcommit.h, design.md 5.9). FS_OK when nothing is left to do. */
int  fs_recover(void);
/* At every mount, after fs_recover (review-2 I9): one write probe. When the card refuses writes, every later change
 * (upload, delete, rename, move, mkdir) answers FS_EROFS until the next mount finds it writable. */
int  fs_probe_writable(void);
/* At mount, after fs_probe_writable, before the host sees the volume: fs_mkdir without the disk claim (the host has
 * not been given the card yet). The folder's parent is given room first like any folder (fc_mkdir). */
int  fs_mkdir_at_mount(const char *rel);
/* Firmware only (main/fsops_esp.c): fs_init on SD_MOUNT and ".hooploop" with sdcard_lock/unlock,
 * refresh_close_data_files, refresh_request(REFRESH_CHANGED), esp_vfs_fat_info and timekeep_now. Call before the
 * SD card is mounted (refresh_prepare_sd runs fs_recover). */
void fs_esp_init(void);
