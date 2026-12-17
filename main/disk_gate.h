#pragma once
/* disk_gate: may the dongle change the disk now? Pure decision logic, host-tested by test/host/test_disk_gate.c;
 * the firmware wiring is refresh_exclusive_begin/end (refresh.c) and the host tracking in usb_msc.c. No ESP-IDF, no
 * globals, no allocation. See docs/app-link/design.md section 7.1.
 *
 * One owner of the disk at a time. The machine (or a PC) writes the volume as raw sectors and caches its FAT; the
 * dongle writes through FatFs and caches its own. A dongle-side change is therefore made only while the host is
 * detached (VBUS off), and the detach is refused while the host is evidently still writing:
 *
 *   - no usable disk                                         -> DG_NO_DISK
 *   - the stick itself is busy (a web stream open, a remount) -> DG_BUSY_STICK
 *   - the host let go (eject, or ALLOW after PREVENT)         -> DG_GO, even inside the quiet window
 *   - the host wrote within DG_QUIET_MS                       -> DG_BUSY_HOST
 *   - the host read within DG_READ_QUIET_MS (not polling)     -> DG_BUSY_HOST
 *   - otherwise                                               -> DG_GO
 *
 * Writers are serialised by dg_writer_t: one owner, re-entrant for that owner (a WebDAV MOVE is two fsops steps
 * inside one detach), any other owner is refused with DG_BUSY_WRITER, never queued.
 * Times are ms on one monotonic clock; 0 means "never"; ages use unsigned subtraction, so a wrap is harmless. */
#include <stdbool.h>
#include <stdint.h>

#define DG_QUIET_MS 3000u   /* the same window the coherency re-mount waits for (refresh.c QUIET_MS) */
/* Reads (review-2 I2): a read within this window means the machine is loading a design or mounting the disk, and a
 * detach would fail that read. Bounded: a host that reads without a DG_READ_QUIET_MS pause for DG_READ_CAP_MS is
 * polling, and reads stop counting, so a polling machine cannot starve sends. */
#define DG_READ_QUIET_MS 1000u
#define DG_READ_CAP_MS   10000u

typedef enum {
    DG_GO = 0,
    DG_BUSY_HOST,     /* the machine/PC wrote within DG_QUIET_MS and has not let go */
    DG_BUSY_WRITER,   /* another writer holds the disk */
    DG_BUSY_STICK,    /* the dongle is in the middle of something that a detach would break */
    DG_NO_DISK,       /* no card, or the volume is not mounted */
} dg_result_t;

/* What the host has said about letting go, since it last enumerated the disk. */
typedef struct {
    bool released;    /* eject (START STOP UNIT, LoEj=1 Start=0) or ALLOW after PREVENT */
    bool prevent;     /* the host asked to PREVENT medium removal and has not ALLOWed it yet */
} dg_host_t;

void dg_host_attach(dg_host_t *h);                                   /* a new enumeration: nothing let go */
void dg_host_write(dg_host_t *h);                                    /* the host wrote: it holds the disk again */
void dg_host_start_stop(dg_host_t *h, bool start, bool load_eject);  /* START STOP UNIT */
void dg_host_prevent_allow(dg_host_t *h, bool prevent);              /* PREVENT ALLOW MEDIUM REMOVAL */

typedef struct {
    bool disk_ok;              /* card mounted and the volume usable */
    bool stick_busy;           /* refresh/remount running, or a web stream holds the volume open */
    bool host_released;        /* dg_host_t.released */
    uint32_t last_host_write;  /* ms of the host's last WRITE10, 0 = never */
    uint32_t last_host_read;   /* ms of the host's last READ10, 0 = never */
    uint32_t read_burst_start; /* ms the current run of reads (gaps < DG_READ_QUIET_MS) began */
} dg_input_t;

/* Read tracking (usb_msc.c, from the READ10 callback): last read and the start of the current burst. */
typedef struct { uint32_t last, burst_start; } dg_reads_t;
void dg_host_read(dg_reads_t *r, uint32_t now);

/* ---- media change (review-3 I2) ----
 * The board has no card-detect pin: the refresh task finds a swap by polling (CMD13 fails twice, or the boot
 * sector's volume serial differs) and calls dg_media_changed() when it serves the new card. The USB callbacks ask
 * dg_media_gate() before TEST UNIT READY, READ10 and WRITE10: the first command after a change answers UNIT
 * ATTENTION 06/28/00 ("not ready to ready change, medium may have changed"), once, so the host drops what it
 * cached of the old card. The refresh task also cycles VBUS, for hosts that ignore unit attention. */
typedef struct { bool changed; } dg_media_t;
typedef enum { DG_CMD_OK, DG_CMD_NO_MEDIUM, DG_CMD_BUSY, DG_CMD_CHANGED } dg_cmd_t;
void dg_media_changed(dg_media_t *m);                                /* refresh task */
dg_cmd_t dg_media_gate(dg_media_t *m, bool present, bool ready);     /* USB task: consumes the change */

dg_result_t dg_decide(const dg_input_t *in, uint32_t now);

/* How long until a refused DG_BUSY_HOST would pass, for a "try again in N s" hint (0 when not busy). */
uint32_t dg_wait_ms(const dg_input_t *in, uint32_t now);

/* Writer token. owner 0 means free; owners are non-zero ids (the firmware uses the task handle). */
typedef struct {
    uint32_t owner;
    uint32_t depth;
} dg_writer_t;

/* DG_GO when the token was free (now held, depth 1) or already held by owner (depth + 1); DG_BUSY_WRITER otherwise.
 * owner 0 is refused (DG_BUSY_WRITER). *outer (may be NULL) is true only for the first, outermost take. */
dg_result_t dg_writer_take(dg_writer_t *w, uint32_t owner, bool *outer);
/* Drops one level; returns true when that was the outermost level (the token is free again). A release by a
 * non-owner, or on a free token, changes nothing and returns false. */
bool dg_writer_give(dg_writer_t *w, uint32_t owner);
