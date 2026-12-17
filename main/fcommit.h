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
 * One upload at a time. */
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
bool fc_reserved_name(const char *name);           /* ~HLxxxxx.NEW / .OLD: never listed, never addressable */
/* At mount: creates and removes a file in the stick's folder. FS_EROFS when the card refuses (a locked or
 * write-protected card, or one that fails its writes: the card cannot tell us which). */
int  fc_probe_writable(void);
