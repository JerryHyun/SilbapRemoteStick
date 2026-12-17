#pragma once
/* fcommit: how a received file becomes a file on the card, and how a card is put right after a power cut, a link
 * loss or a card pull at any point of that. One procedure, written once, against fsio.h (real FatFs on the device and
 * in the host power-cut test). The full procedure, its names, its cut-point table and the FatFs reasoning are in
 * docs/app-link/design.md "File commit". In short:
 *
 *   begin   write record R (.hooploop/RECV.JNL: folder D, id), then create the hidden temp D/~HLxxxxx.NEW
 *   write   data into the temp (16 KiB steps, fsops)
 *   close   f_close = f_sync: data, FAT, entry on the card; then the caller reads the temp back and checks the CRC
 *   commit  checks the name on the volume as it is now (the host is detached, the volume freshly mounted), then
 *           record C (.hooploop/COMMIT.JNL: D, id, final name), then
 *           [replace] rename D/NAME -> D/~HLxxxxx.OLD, rename temp -> D/NAME, unlink the .OLD, then drop C and R
 *   recover at every mount (boot, card insert) before the host sees the disk: reads R and C and finishes or rolls
 *           back so that exactly one intact file has the name (the old one or the new one, never neither), and no
 *           two entries share a cluster chain (fsio_forget, never unlink, drops the duplicate one).
 *
 * The caller (fsops.c) holds the SD lock for each call and the disk claim (host detached) from begin to the end.
 * One upload at a time. Records carry the identity (first cluster, size, date stamp) of every entry they act on;
 * recovery acts only on entries that match, so a stale record never touches a file saved later. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "fsio.h"

#define FC_TEMP_PREFIX "~HL"   /* reserved: ~HL + 5 hex + .NEW / .OLD, ~HLG + 4 hex + .TMP (8.3, no long name) */
typedef struct fc_up fc_up_t;

/* stick_dir: the stick's own folder, volume-relative (".hooploop"); made when missing. */
void fc_init(const char *stick_dir);
/* dir: volume-relative folder of the final file (must exist); longest_name: the longest name commit may use (the
 * folder is given room for it first, see "room" in fcommit.c). FS_EBUSY while another upload is open. */
int  fc_begin(const char *dir, const char *longest_name, fc_up_t **out);
int  fc_write(fc_up_t *u, const void *p, size_t n);
int  fc_close(fc_up_t *u);                          /* idempotent */
int  fc_open_temp(fc_up_t *u, fsio_file_t **f);    /* after fc_close: the temp as stored, for the read-back */
/* The whole commit in one call (one lock hold). name: final name in dir (FAT-safe). replace=false: FS_EEXIST when the
 * name exists (the upload stays open: the caller may try another name or abort). replace=true: an existing file is
 * replaced (FS_EEXIST for a folder, FS_EROFS for a read-only file). mtime 0 = keep FatFs's stamp. On FS_OK the upload
 * is consumed; on another error it is too (rolled back: the temp is gone, an existing file is as it was). */
int  fc_commit(fc_up_t *u, const char *name, bool replace, int64_t mtime, bool *replaced);
void fc_abort(fc_up_t *u);                          /* removes the temp and R; NULL is fine */
/* Finishes or rolls back whatever records say was in progress. Call with the volume mounted, before the host sees it.
 * FS_OK when nothing is left to do. Idempotent: a cut during recovery is recovered by the next call. */
int  fc_recover(void);
bool fc_reserved_name(const char *name);           /* ~HLxxxxx.NEW/.OLD/.MOV, any case: never listed or addressable */

/* Directory changes, each one journaled or ordered so that a cut at any sector (and a second cut inside the recovery)
 * leaves no two entries on one chain, no folder grown over stale bytes, and the object under exactly one name:
 *   fc_relink  rename and/or move a file or a folder (record M, the destination given room first; a case-only
 *              change goes through ~HLxxxxx.MOV). FS_EEXIST when the destination name is another object.
 *   fc_mkdir   a new folder (its parent given room first; f_mkdir zeroes the new cluster before linking it).
 *   fc_remove  a file or an empty folder (f_unlink: entry first, chain second). FS_EINUSE for the open upload's folder
 *              or one above it.
 * Paths are volume-relative and FAT-safe; same lock and claim rules as the upload. */
int  fc_relink(const char *src_dir, const char *src_name, const char *dst_dir, const char *dst_name);
int  fc_mkdir(const char *parent, const char *name);
int  fc_remove(const char *path);
/* true when path is the open upload's folder or a folder above it (review-3 I5): it may not be moved or removed. */
bool fc_path_in_use(const char *path);
/* true when a record may be left on the card (a cut, or a failed step or drop) and no upload is open. */
bool fc_records_left(void);
/* fc_recover when fc_records_left(): called before the host is given the card back, so no record outlives the
 * operation that wrote it into a time when the machine can change the card (review-3 I4). */
int  fc_settle(void);
/* At mount: creates and removes a file in the stick's folder. FS_EROFS when the card refuses (a locked or
 * write-protected card, or one that fails its writes: the card cannot tell us which). */
int  fc_probe_writable(void);
