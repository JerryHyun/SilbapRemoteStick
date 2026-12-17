#pragma once
#include <stdint.h>
/* What fsops needs from the firmware. Host tests pass fakes that count calls; main/fsops_esp.c binds the real ones. */
typedef struct {
    void (*lock)(void); void (*unlock)(void);   /* firmware: sdcard_lock/unlock (recursive) */
    void (*close_catalog_files)(void);          /* firmware: cat_close_files(live) — called under lock */
    void (*changed)(void);                      /* firmware: refresh_request(REFRESH_CHANGED) — called after unlock */
    void (*activity)(void);                     /* firmware: refresh_activity — called after unlock, on every mutation */
    uint64_t (*free_bytes)(void);               /* free space on the card; called under lock */
    int64_t (*now)(void);                       /* timekeep_now: Unix seconds */
    /* The disk-ownership gate (disk_gate.h). claim: called before a mutation touches the card, never under the lock;
     * FS_OK = the disk is detached from the host and this caller owns it (re-entrant for the same caller), else an
     * FS_EBUSY / FS_EBUSY_HOST / FS_EIO code and nothing was touched. release: once per successful claim, after
     * the last step; the outermost release re-attaches the disk. Firmware: refresh_exclusive_begin/end. NULL = no
     * gate (host tests that do not exercise it). */
    int  (*claim)(void);
    void (*release)(void);
} fs_hooks_t;
