#include "refresh.h"
#include "stack_mark.h"
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "board.h"
#include "applink.h"
#include "card_prep.h"
#include "diag.h"
#include "fsio.h"
#include "fsops.h"
#include "fs_names.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lcd_ui.h"
#include "refresh_policy.h"
#include "sdcard.h"
#include "usb_msc.h"
#include "webcore.h"

static const char *TAG = "refresh";
/* +1 after every exclusive section and every card (re)insert (refresh_generation). */
static volatile uint32_t s_generation;
static uint32_t s_gen_seen_write;             /* refresh task only: host write stamp the generation last covered */

/* The names the disk does not show as "content" (dot names, Windows/macOS clutter).
 * One rule for the web and the empty-card check; see fs_names.h. */

void refresh_prepare_sd(void) {
    /* The file commit's mount-time recovery (fcommit.h, design.md "File commit"): before the host ever sees this
     * volume, finish or roll back a send a power cut, link loss or card pull interrupted. The FatFs drive can differ
     * per mount (ff_diskio_get_drive), so fsio learns it here. The old firmware's SILBAP_DIR "/tmp/up-*" leftovers
     * are left alone on purpose: one of them may share its cluster chain with a live file after a cut in the old
     * cross-folder rename (review-2 M1), and deleting it would free that file's clusters. */
    fsio_set_root(sdcard_ff_drive());
    if (fs_recover() != FS_OK) ESP_LOGE(TAG, "file commit recovery did not finish; it is retried at the next mount");
    stack_mark("after recovery");                /* main task at boot, refresh task at a card insert (review-3 M1) */
    bool ro = fs_probe_writable() != FS_OK;
    if (ro) ESP_LOGW(TAG, "the card refuses writes: sends answer READ_ONLY until it is replaced");
    lcd_ui_set_card_read_only(ro);
    /* f_getfree counts the whole FAT when FSINFO has no valid free count (seconds on a big card): do it now, while
     * USB is not READY yet, so fsops' upload space check never stalls READ10s with that scan (FatFs keeps the count) */
    uint64_t total = 0, free_b = 0;
    esp_vfs_fat_info(SD_MOUNT, &total, &free_b);
    int visible = 0;
    DIR *d = opendir(SD_MOUNT);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..") && !fs_hidden_name(e->d_name)) visible++;
        closedir(d);
    }
    if (!visible) {   /* empty card: give the machine its usual folder */
        for (int i = 0; i < FS_LAYOUT_DIRS_N; i++)   /* through the folder-growth guard, like every folder (review-4 M2) */
            (void)fs_mkdir_at_mount(fs_layout_dirs[i]);
    }
}


#define TICK_MS          100
#define SD_POLL_MS       2000
#define BLINK_MS         300
/* How often the volume may be counted, at most. Every web mutation (fsops' changed()) asks for a count; the flag
 * coalesces a burst (an upload fires one per chunk, a folder delete runs for seconds) into one walk. 5 s is wider
 * than the 3 s quiet window of the coherency re-mount, so the count normally happens just after a re-mount has
 * re-read the FAT: it then includes what the machine saved over USB, not what FatFs had cached before. */
#define COUNT_MIN_MS     5000u
/* Bound on one walk. A pathological card (a FAT32 directory chain many thousands of entries long) must not own the
 * watcher: at ~0.2-0.5 ms per entry (readdir plus stat plus two lock hand-overs) 5000 entries is ~1-2.5 s of SD
 * work spread over 5000 short lock holds, and the presence poll and the LED still run on the ticks in between. A
 * real embroidery card holds hundreds of entries. Hitting the cap is logged at ESP_LOGW and the counts are
 * published as the lower bound they are, rather than left at the previous value. */
/* Same depth bound api_files' /api/count uses (COUNT_MAX_DEPTH): a folder deeper than this is counted, not
 * descended into. Nothing the web can address lives below it. */
#define CNT_MAX_DEPTH    24
/* Coherency: the machine writes the volume as raw sectors over USB MSC, behind FatFs's back, so the FAT and
 * directory window FatFs caches in the FATFS object go stale in both directions. Drop and re-mount it, but
 * only when the bus has been quiet this long (the machine's last READ10/WRITE10, the web's last mutation, and
 * the last re-mount all count). REMOUNT_MIN_MS is the same window used as a floor between re-mounts, so a
 * volume nobody touches is still refreshed about every 3 s but never twice inside one window. */
#define QUIET_MS         3000
#define REMOUNT_MIN_MS   3000

static TaskHandle_t s_task;
static bool s_sd_ok;
static bool s_fs_ok;                          /* refresh task only: the mounted volume is usable (last re-mount worked) */
static uint32_t s_serial;                     /* FAT volume serial of the volume the mount is for */
static volatile uint32_t s_web_activity_ms;   /* last fsops mutation, stamped by refresh_activity() */
static uint32_t s_last_remount_ms;            /* refresh task only */
static volatile bool s_count_due;             /* a change (or a fresh mount) asked for a re-count */
static uint32_t s_last_count_ms;              /* refresh task only; 0 = never counted */
static uint32_t s_count_seen_write;           /* usb_msc_last_write_ms() taken when the last count started */
static const settings_t *s_set;                /* auto_refresh decides whether changes re-enumerate the host */
/* Re-enumeration (VBUS off/on): the host caches the directory, so it only re-reads it after a genuine unplug.
 * s_forced_req_ms: the last REFRESH_FORCED request (button, POST /api/refresh), 0 = none pending.
 * s_replug_seen_web_ms: the web change stamp already covered by a cycle, so one upload or a burst of them coalesces
 * into one cycle instead of one per chunk. The host's own writes are deliberately not tracked here (rp_replug_request). s_last_replug_ms: the floor between automatic cycles, like s_last_remount_ms. */
static volatile uint32_t s_forced_req_ms;
static uint32_t s_last_replug_ms;             /* refresh task only */
static uint32_t s_replug_seen_web_ms;
static uint32_t s_wait_log_ms;                /* refresh task only: rate-limits the "still waiting" debug line */

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static refresh_status_t s_status;  /* guarded by s_mux */

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

void refresh_activity(void) { s_web_activity_ms = now_ms(); }

/* Milliseconds since the last of the given stamps. A zero stamp is "never", so it is ignored; with no stamp at
 * all the volume has been quiet since boot (idle = now), which re-mounts once at 3 s: harmless and desirable.
 * Ages, not raw stamps: a 32-bit ms counter wraps. */
static uint32_t since_last(uint32_t now, const uint32_t *stamps, size_t n) {
    uint32_t idle = now;
    for (size_t i = 0; i < n; i++)
        if (stamps[i]) {
            uint32_t age = now - stamps[i];
            if (age < idle) idle = age;
        }
    return idle;
}

/* Kept for the API surface: with no catalog to rebuild there is nothing to debounce. It wakes the watcher so a
 * caller that just changed the card (button, settings) gets the coherency step without waiting a tick, and it asks
 * for a re-count of the volume (coalesced by COUNT_MIN_MS in refresh_task). REFRESH_FORCED additionally asks for a
 * replug cycle that runs even when nothing changed: the web's "미싱에 반영" button. The stamp is the debounce. */
void refresh_request(refresh_kind_t kind) {
    if (kind == REFRESH_FORCED) __atomic_store_n(&s_forced_req_ms, now_ms(), __ATOMIC_RELEASE);
    s_count_due = true;
    if (s_task) xTaskNotifyGive(s_task);
}

void refresh_status(refresh_status_t *out) {
    portENTER_CRITICAL(&s_mux);
    *out = s_status;
    portEXIT_CRITICAL(&s_mux);
}

/* The counts are published separately: the walk runs on the refresh task and must not touch busy, which stays the
 * user-visible "an operation is in progress" flag (there is none during a background count). */
static void status_counts_set(uint32_t files, uint32_t dirs, bool partial) {
    portENTER_CRITICAL(&s_mux);
    s_status.files = files; s_status.dirs = dirs; s_status.partial = partial;
    portEXIT_CRITICAL(&s_mux);
}

static void status_set(bool busy, bool sd_ok) {
    bool fs_ok = sd_ok && s_fs_ok;
    portENTER_CRITICAL(&s_mux);
    s_status.busy = busy; s_status.sd_ok = sd_ok; s_status.fs_ok = fs_ok; s_status.started = true;
    if (!fs_ok) { s_status.files = s_status.dirs = 0; s_status.partial = false; }   /* no usable volume, no contents: never report the last card's */
    portEXIT_CRITICAL(&s_mux);
}

/* The volume is no longer usable although the card is still in the slot: a re-mount failed twice. Keep the card
 * (the presence poll retries the mount), but stop claiming /sd works: every access now returns EIO. */
/* LED colours. Declared here because fs_broken() below uses LED_RED and an enumerator cannot be
 * forward-declared; led_state() itself is defined further down. */
enum { LED_YELLOW, LED_GREEN, LED_BLUE, LED_RED };
static void led_state(int st);                 /* defined below */

static void fs_broken(void) {
    bool had = s_fs_ok;
    s_fs_ok = false;
    status_set(false, s_sd_ok);
    /* Say why to the app: a card whose type or size no machine can use is "needs preparing", not a dead end. The
     * classification is made here, on the refresh task (review-2 I10), on the mount that is already open. */
    if (s_sd_ok) card_prep_classify_mounted();
    led_state(LED_RED);
    if (had) ESP_LOGE(TAG, "the volume is not mounted after a failed re-mount: file operations fail until it recovers");
}


/* ---- counting the volume ----
 * One depth-first walk from SD_MOUNT, with exactly the rules /api/list applies, so the header numbers and the
 * listing cannot disagree: "." and ".." are skipped, fs_hidden_name() names are skipped (the listing hides them
 * unless ?hidden=1, and the header always counts the visible ones), and anything starting with ".hooploop" (or the
 * old ".silbap", which the firmware never deletes) is skipped (never exposed). That last rule is also what keeps the
 * upload temp folder out of the count: SILBAP_DIR is SD_MOUNT "/.hooploop", so SILBAP_DIR "/tmp" is /sd/.hooploop/tmp, and the prefix test runs at the root
 * before that directory is ever opened. Verified, not assumed: the temp folder is a dot name under the root.
 *
 * The lock is taken once per entry (the readdir that finds it plus the stat that classifies it), per opendir and per
 * closedir, never across the walk: the same discipline as api_files' dir_next. A directory listing is a handful of
 * sectors from FatFs's window, so each hold is short (one sector over 4-bit SD at 20 MHz is ~130 us, and FatFs
 * usually has the sector cached); a USB READ10 waits for at most one of those, never for the walk. The
 * price is that the answer is a snapshot stitched from many instants: a file deleted while the walk is in another
 * folder is counted, one created behind the cursor is not. That is fine for a header figure refreshed on the next
 * change anyway; it is not, and must not be used as, an atomic count. */
typedef struct { uint32_t files, dirs, entries; bool capped, partial; } count_t;   /* partial: a folder was not read */

/* One path, one name and one stat buffer for the whole walk: only the refresh task walks. */
static char s_cpath[sizeof SD_MOUNT + WC_PATH_MAX + 2];
static char s_cname[256];
static struct stat s_cstat;

enum { CNT_EOD = 0, CNT_ENT = 1 };

/* The next entry the listing would show, with the same rules and the same lock bracketing as api_files' dir_next:
 * one sdcard_lock around the readdir that finds it and the stat that classifies it, so the directory handle is
 * never used outside the lock and no USB read waits on the whole walk. The path is left in s_cpath for the caller's
 * recursion; the caller clears it back to len. */
static int cnt_next(DIR *d, size_t len, char *name, size_t nsz, bool *isdir) {
    int rc = CNT_EOD;
    sdcard_lock();
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (!strncmp(e->d_name, ".hooploop", 9) || !strncmp(e->d_name, ".silbap", 7)) continue;   /* stick folders, old and new */
        if (fs_hidden_name(e->d_name)) continue;
        size_t nl = strlen(e->d_name);
        if (nl >= nsz) continue;                           /* longer than any name the web accepts */
        if (len + 1 + nl >= sizeof s_cpath) continue;      /* deeper than the web can address */
        strcpy(name, e->d_name);
        s_cpath[len] = '/';
        memcpy(s_cpath + len + 1, e->d_name, nl + 1);
        if (stat(s_cpath, &s_cstat) != 0) { s_cpath[len] = 0; continue; }   /* vanished since the readdir */
        *isdir = S_ISDIR(s_cstat.st_mode);
        rc = CNT_ENT;
        break;
    }
    sdcard_unlock();
    return rc;
}

/* Depth-first, stopping only at the entry cap (c->capped). A folder that cannot be opened, or sits at CNT_MAX_DEPTH,
 * is counted but not descended into: the web cannot address anything below the depth bound (wc_norm_path caps a
 * path at WC_PATH_MAX), so nothing its listing would show is lost. No recursion (review-3 M1, tools/stack_gate.py):
 * the open folders and their path lengths are an explicit stack of CNT_MAX_DEPTH levels. */
static void count_dir(size_t len0, count_t *c) {
    static DIR *stk[CNT_MAX_DEPTH];
    static size_t lens[CNT_MAX_DEPTH];
    sdcard_lock();
    DIR *d = opendir(s_cpath);
    sdcard_unlock();
    if (!d) { c->partial = true; return; }
    int top = 0;
    stk[0] = d; lens[0] = len0;
    while (top >= 0) {
        size_t len = lens[top];
        bool isdir = false;
        if (c->capped || cnt_next(stk[top], len, s_cname, sizeof s_cname, &isdir) == CNT_EOD) {
            sdcard_lock();
            closedir(stk[top]);
            sdcard_unlock();
            if (--top >= 0) s_cpath[lens[top]] = 0;   /* back to the parent's path */
            continue;
        }
        if (c->entries >= CNT_MAX_ENTRIES) { c->capped = true; s_cpath[len] = 0; continue; }
        c->entries++;
        if (isdir) {
            if (!fs_layout_dir(s_cpath + strlen(SD_MOUNT) + 1)) c->dirs++;   /* the stick's own folders are not content */
            if (top + 1 < CNT_MAX_DEPTH) {
                sdcard_lock();
                DIR *sub = opendir(s_cpath);
                sdcard_unlock();
                if (sub) { top++; stk[top] = sub; lens[top] = len + 1 + strlen(s_cname); continue; }
            }
            c->partial = true;                       /* not descended: its files are not in the count */
        } else c->files++;
        s_cpath[len] = 0;
    }
}

/* Runs on the refresh task only. Publishes the counts; the caller decides when. */
static void count_volume(void) {
    /* Stamp the write cursor before the walk, not after: a sector the machine writes while the walk is running is
     * then still "unseen", so the re-mount after the quiet window re-arms the count instead of the walk silently
     * publishing a number that missed the new file. */
    uint32_t w0 = usb_msc_last_write_ms();
    count_t c = {0, 0, 0, false, false};
    strcpy(s_cpath, SD_MOUNT);
    count_dir(strlen(SD_MOUNT), &c);
    if (c.capped) ESP_LOGW(TAG, "count stopped at %u entries: %u files, %u folders so far (volume is larger)",
                           (unsigned)CNT_MAX_ENTRIES, (unsigned)c.files, (unsigned)c.dirs);
    status_counts_set(c.files, c.dirs, c.partial);
    s_count_seen_write = w0;
}


/* ---- LED: none of this file's business any more ----
 * lcd_ui owns the LED and the LCD: the scene it draws decides the colour (docs/app-link/design.md, "The LCD").  The
 * calls below stay where the states change, as markers of what the LED used to follow, and do nothing. */
/* The enum is up here, not next to led_state() below, because fs_broken() (which precedes the LED section)
 * uses LED_RED and an enumerator cannot be forward-declared. */
static void led_state(int st) { (void)st; }
void refresh_led_reset(void) {}

/* Takes the card away from USB, then unmounts. State first (new reads bounce), then the lock (an in-flight
 * READ10 finishes) and the mount that the callbacks use. */
static void sd_gone(void) {
    ESP_LOGW(TAG, "SD card removed");
    lcd_ui_set_card_read_only(false);
    usb_msc_set_state(MSC_NO_MEDIUM);
    usb_msc_set_volume(NULL);
    sdcard_unmount();
    s_sd_ok = false;
    s_fs_ok = false;
    s_serial = 0;
    status_set(false, false);
    led_state(LED_RED);
}

static void replug(const char *why);

/* The disk is only served to the host once /sd is mounted: the two views are the same partition. */
static bool sd_inserted(void) {
    led_state(LED_YELLOW);
    if (sdcard_mount() != ESP_OK) return false;
    sdcard_lock(); refresh_prepare_sd(); sdcard_unlock();
    const card_vol_t *v = sdcard_volume();
    if (!v) { sdcard_unmount(); return false; }   /* mounted but no window: cannot happen, but never serve garbage */
    /* Another medium than the one the host last saw (the slot was empty, or held another card): the host must
     * drop everything it cached of the old one before it writes. The first command answers UNIT ATTENTION
     * "medium may have changed", and the bus is cycled as for a refresh, for hosts that ignore unit attention.
     * The old card's state is gone already: sd_gone() unmounted it (FatFs objects of the old mount fail
     * validation), refresh_prepare_sd() ran this card's own recovery (which forgets the old card's open upload),
     * and the generation below ends every listing cursor (review-3 I2). */
    usb_msc_media_changed();
    usb_msc_set_volume(v);
    usb_msc_set_state(MSC_READY);
    ESP_LOGI(TAG, "SD card inserted");
    replug("another card");
    s_sd_ok = true;
    s_fs_ok = true;
    s_serial = sdcard_volume_serial();
    s_last_count_ms = 0;                          /* a new volume: count it on the next tick, not after COUNT_MIN_MS */
    s_generation++;                               /* another disk: a listing cursor from before means nothing */
    s_count_due = true;
    status_set(false, true);
    led_state(LED_GREEN);
    /* The host has just enumerated this medium: everything on it is current to it, so no replug and no stale
     * request carried over from the card that was here before. */
    s_forced_req_ms = 0;
    s_replug_seen_web_ms = s_web_activity_ms;
    return true;
}

/* Take the controller off the bus long enough that the host treats it as a real unplug and re-reads the
 * directory, then put it back. Straight-line on purpose: everything between the two calls is a delay that cannot
 * fail, and there is no return, goto or error branch, so usb_msc_vbus(true) is always reached. The one way to lose
 * the disk until reboot would be to skip it. MSC state deliberately untouched: the medium never went away, the host
 * is only being told to look again, so READ10 answers exactly as before once the gap ends.
 * Modelled on robbellie/embroidery-stick's do_usb_refresh(); 50 ms was debounced away by the machine's host stack,
 * RP_REPLUG_HOLD_MS (500 ms) was not. */
/* Every cycle takes the bus down through here: the device shape (mass storage only, or with the CDC setup channel
 * while the pairing window is open) is chosen while the bus is down, so any replug carries the right one. */
static void bus_off(void) {
    usb_msc_set_shape(applink_window_is_open());
    usb_msc_vbus(false);
}

static void replug(const char *why) {
    uint32_t hold = rp_replug_hold_ms(RP_REPLUG_HOLD_MS);
    ESP_LOGI(TAG, "replug (%s): VBUS off for %u ms so the host re-reads the directory", why, (unsigned)hold);
    bus_off();
    vTaskDelay(pdMS_TO_TICKS(hold));
    usb_msc_vbus(true);
    s_last_replug_ms = now_ms();
}

/* ---- exclusive sections: the disk-ownership gate (disk_gate.h, docs/app-link/design.md 7.1) ----
 * A dongle-side change (web upload/delete/mkdir/rename/move today, the app later) owns the disk for its whole
 * duration: the host is detached first, the change is made, and the host is re-attached once at the end. The
 * detach and the re-attach are the replug above cut in two around the work: the same VBUS calls, the same hold,
 * run on this task so nothing else ever drives VBUS. The writer's task asks (excl_call) and waits; this task decides
 * with dg_decide() at the moment of the detach, so the quiet-window check and the detach cannot be split by a host
 * write arriving in between ticks. While a section is open this task does nothing else (no remount, no replug, no
 * count, no presence poll), so the writer's FatFs state is never dropped under it. */
enum { EXCL_NONE = 0, EXCL_DETACH = 1, EXCL_ATTACH = 2, EXCL_DETACH_PREP = 3 };
static volatile int s_excl_req;               /* writer -> refresh task */
static volatile int s_excl_res;               /* refresh task -> writer (dg_result_t) */
static SemaphoreHandle_t s_excl_done;
static bool s_excl_active;                    /* refresh task only */
static uint32_t s_excl_since;                 /* refresh task only: when VBUS went off */
static dg_writer_t s_writer;                  /* guarded by s_wmux */
static portMUX_TYPE s_wmux = portMUX_INITIALIZER_UNLOCKED;

uint32_t refresh_generation(void) { return s_generation; }

/* prep: card preparation. The machine sees a disk whenever a card is in the slot, mounted or broken (FS_BROKEN keeps
 * MSC READY), so the detach must happen whatever the volume's state (review I3); a failed re-mount is expected and
 * not a refusal, since the card is about to be rewritten. */
static dg_input_t gate_input(bool disk_ok) {
    return (dg_input_t){
        .disk_ok = disk_ok,
        .stick_busy = fs_inflight() != 0,     /* a WebDAV GET stream holds a FIL: a remount would break it */
        .host_released = usb_msc_host_released(),
        .last_host_write = usb_msc_last_write_ms(),
        .last_host_read = usb_msc_last_read_ms(),        /* review-2 I2: never detach under a READ10 burst */
        .read_burst_start = usb_msc_read_burst_start_ms(),
    };
}

/* Pairing window opened or closed: the CDC setup channel comes or goes with one replug, when the gate agrees (no card
 * needed: the machine may see no medium and still need the shape). That replug also serves a pending forced refresh
 * (a short press closes the window and asks for one): one disconnect, not two. */
static void shape_tick(uint32_t now) {
    dg_input_t gi = gate_input(true);
    bool want = usb_msc_set_shape(applink_window_is_open());
    if (rp_shape(want, usb_msc_cdc_on(), dg_decide(&gi, now) == DG_GO) != RP_RUN) return;
    __atomic_store_n(&s_forced_req_ms, 0, __ATOMIC_RELEASE);
    replug(want ? "window open" : "window closed");
}

static dg_result_t excl_detach(uint32_t now, bool prep) {
    dg_input_t in = gate_input(prep ? s_sd_ok : s_sd_ok && s_fs_ok);
    dg_result_t r = dg_decide(&in, now);
    if (r != DG_GO) {
        diag_note('G', (int)r);
        ESP_LOGI(TAG, "exclusive refused: %d (host wrote %u ms ago, released %d)", (int)r,
                 in.last_host_write ? (unsigned)(now - in.last_host_write) : 0u, (int)in.host_released);
        return r;
    }
    /* State first (a READ10 that slips in answers NOT READY), then the bus: the host sees an unplug. */
    usb_msc_set_state(MSC_BUSY);
    bus_off();
    s_excl_since = now_ms();
    s_excl_active = true;
    lcd_ui_set_busy(prep ? LS_BUSY_PREP : LS_BUSY_DISK);   /* the disk is away from the machine: the LCD says so */
    /* Re-read the FAT the host may have changed since the last coherency re-mount: the writer must allocate from
     * the volume as it is now, not from FatFs's cached view. Taken under sdcard_lock, so an in-flight READ10 or
     * WRITE10 has finished first. */
    /* Card preparation re-mounts a usable volume too and counts it below: card_prep.c formats only a card with no
     * user file (review-4 S5). */
    if ((!prep || s_fs_ok) && sdcard_remount() != ESP_OK) {
        diag_note('X', 0);
        ESP_LOGW(TAG, "exclusive: re-mount failed; giving the disk back");
        if (rp_attach(false, sdcard_present()) == RP_ATTACH_GONE) sd_gone();   /* no medium, not a failing READY */
        else fs_broken();
        uint32_t hold = rp_replug_hold_ms(RP_REPLUG_HOLD_MS);
        vTaskDelay(pdMS_TO_TICKS(hold));
        usb_msc_set_state(s_sd_ok ? MSC_READY : MSC_NO_MEDIUM);
        usb_msc_vbus(true);
        s_excl_active = false;
        lcd_ui_set_busy(LS_BUSY_NONE);
        s_last_replug_ms = now_ms();
        return DG_BUSY_STICK;
    }
    s_last_remount_ms = now;
    if (prep && s_fs_ok) count_volume();
    ESP_LOGI(TAG, "exclusive: host detached for a dongle-side change");
    return DG_GO;
}

/* Straight-line like replug(): whatever happened in the section, VBUS comes back on. FatFs has already written its
 * FAT and directory sectors: every fsops step ends in close/unlink/rename/mkdir, each of which runs FatFs's sync_fs
 * before returning, so the re-mount below drops a clean window. */
static void excl_attach(void) {
    esp_err_t e = sdcard_remount();
    switch (rp_attach(e == ESP_OK, e == ESP_OK || sdcard_present())) {
    case RP_ATTACH_READY:
        if (!s_fs_ok || !s_sd_ok) { s_fs_ok = true; s_sd_ok = true; status_set(false, true); }
        /* The volume now in the slot, also after card preparation wrote a new one: the presence poll compares
         * against this, so a prepared card is not taken for a swap and dropped a second time (review-2 M4). */
        {
            uint32_t ser = sdcard_volume_serial();
            if (ser != s_serial) usb_msc_media_changed();   /* card preparation wrote a new volume */
            s_serial = ser;
        }
        break;
    case RP_ATTACH_BROKEN:
        diag_note('A', (int)e);
        ESP_LOGW(TAG, "exclusive: re-mount after the change failed: %s", esp_err_to_name(e));
        fs_broken();
        break;
    case RP_ATTACH_GONE:
        ESP_LOGW(TAG, "exclusive: no card after the change: the host sees no medium");
        sd_gone();                            /* MSC_NO_MEDIUM before VBUS comes back (review-2 M4) */
        break;
    }
    uint32_t hold = rp_replug_hold_ms(RP_REPLUG_HOLD_MS);
    uint32_t away = now_ms() - s_excl_since;
    if (away < hold) vTaskDelay(pdMS_TO_TICKS(hold - away));   /* the host must see a real unplug */
    usb_msc_set_state(s_sd_ok ? MSC_READY : MSC_NO_MEDIUM);
    usb_msc_vbus(true);
    s_excl_active = false;
    lcd_ui_set_busy(LS_BUSY_NONE);
    uint32_t now = now_ms();
    s_last_replug_ms = now;
    s_last_remount_ms = now;
    /* The host re-enumerates now and reads the new directory: everything up to here is shown to it, so no extra
     * automatic replug for the change stamps the writer left behind. */
    s_replug_seen_web_ms = s_web_activity_ms;
    s_count_due = true;
    s_generation++;
    ESP_LOGI(TAG, "exclusive: host attached again after %u ms", (unsigned)(now - s_excl_since));
}

/* Runs on the writer's task: hands one request to the refresh task and waits for its answer. */
static dg_result_t excl_call(int req) {
    if (!s_task || !s_excl_done) return DG_NO_DISK;
    if (xTaskGetCurrentTaskHandle() == s_task) return DG_BUSY_STICK;   /* would wait for itself */
    s_excl_req = req;
    xTaskNotifyGive(s_task);
    xSemaphoreTake(s_excl_done, portMAX_DELAY);   /* the refresh task always answers: at most a remount + 2 s */
    return (dg_result_t)s_excl_res;
}

static uint32_t me(void) { return (uint32_t)(uintptr_t)xTaskGetCurrentTaskHandle(); }

static dg_result_t exclusive_begin(int req) {
    bool outer = false;
    portENTER_CRITICAL(&s_wmux);
    dg_result_t r = dg_writer_take(&s_writer, me(), &outer);
    portEXIT_CRITICAL(&s_wmux);
    if (r != DG_GO || !outer) return r;           /* refused, or a nested step of the same writer */
    r = excl_call(req);
    if (r != DG_GO) {
        portENTER_CRITICAL(&s_wmux);
        dg_writer_give(&s_writer, me());
        portEXIT_CRITICAL(&s_wmux);
    }
    return r;
}
dg_result_t refresh_exclusive_begin(void) { return exclusive_begin(EXCL_DETACH); }
dg_result_t refresh_exclusive_begin_prep(void) { return exclusive_begin(EXCL_DETACH_PREP); }

void refresh_exclusive_end(void) {
    portENTER_CRITICAL(&s_wmux);
    bool last = s_writer.owner == me() && s_writer.depth == 1;
    portEXIT_CRITICAL(&s_wmux);
    if (last) (void)excl_call(EXCL_ATTACH);
    portENTER_CRITICAL(&s_wmux);
    dg_writer_give(&s_writer, me());
    portEXIT_CRITICAL(&s_wmux);
}

/* Refresh task only: serves a pending request. Returns true while a section is open (the tick does nothing else). */
static bool excl_serve(uint32_t now) {
    int req = s_excl_req;
    if (req == EXCL_DETACH || req == EXCL_DETACH_PREP) {
        s_excl_res = (int)excl_detach(now, req == EXCL_DETACH_PREP);
        s_excl_req = EXCL_NONE;
        xSemaphoreGive(s_excl_done);
    } else if (req == EXCL_ATTACH) {
        if (s_excl_active) excl_attach();
        s_excl_res = (int)DG_GO;
        s_excl_req = EXCL_NONE;
        xSemaphoreGive(s_excl_done);
    }
    return s_excl_active;
}

static void refresh_task(void *arg) {
    (void)arg;
    uint32_t next_sd = now_ms();
    int missed = 0;

    s_sd_ok = sdcard_present();
    s_fs_ok = s_sd_ok;
    s_serial = s_sd_ok ? sdcard_volume_serial() : 0;
    status_set(false, s_sd_ok);
    if (!s_sd_ok) { led_state(LED_RED); usb_msc_set_state(MSC_NO_MEDIUM); }
    else {
        led_state(LED_GREEN);
        s_count_due = true;                       /* the volume app_main mounted, before this task existed */
        /* Nothing on the card is unseen by the host: it enumerated this medium a moment ago at boot. */
        s_replug_seen_web_ms = s_web_activity_ms;
    }

    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(TICK_MS));
        uint32_t now = now_ms();

        /* A writer owns the disk (exclusive section): serve its requests and touch nothing else. */
        if (excl_serve(now)) continue;

        /* Pairing window opened or closed: the CDC setup channel comes or goes with one replug, when the gate agrees
         * (no card needed: the machine may see no medium and still need the shape). */
        shape_tick(now);

        /* Coherency: FatFs caches the FAT and the directory window in the FATFS object, while the machine writes
         * the same volume as raw sectors over USB MSC. Once the bus is quiet, drop those caches by mounting the
         * FATFS object again, so the web lists what the machine saved and the machine sees what the web wrote.
         * The MSC state does not change: the host sees the same disk throughout.
         *
         * Two things can make that re-mount destructive, and both are checked here:
         *  - a web operation in flight (fs_inflight(): an open upload temp file, a delete/rename/move/mkdir
         *    between its steps, a WebDAV GET streaming a FIL). f_mount(NULL) does not flush the sector window
         *    (ff.c f_mount), so it would drop a dirty FAT/directory sector and invalidate the open object. The
         *    activity stamps cannot see "still open" (an upload that stalled 4 s ago has an old stamp), so the
         *    counter is the guard; the re-mount waits for the next tick.
         *  - automatic refresh off: the re-mount is as disruptive to the machine as the VBUS cycle (it invalidates
         *    every open object at once) and the setting exists to stop exactly that, so only a forced request
         *    re-mounts. A broken volume is the exception: recovery is retried every tick regardless.
         *
         * Re-enumeration rides on the same quiet window, and after the re-mount: FatFs must have re-read the FAT
         * before the host is told to re-read the directory, or the host would cache the old one again. It runs for
         * a request (button / POST /api/refresh: always, even with no change) or for a web change the host does
         * not know about. One cycle per change: the change stamps are recorded when
         * the cycle runs, so a burst of uploads coalesces into one replug. */
        bool remount_due = false;
        if (s_sd_ok) {
            const uint32_t stamps[] = { usb_msc_last_read_ms(), usb_msc_last_write_ms(), s_web_activity_ms };
            uint32_t idle = since_last(now, stamps, sizeof stamps / sizeof stamps[0]);
            uint32_t since_remount = since_last(now, &s_last_remount_ms, 1);

            /* What asks for a replug: the forced request, else a web change not yet shown to the host (the policy
             * decides, rp_replug_request). The host's own writes never ask: it knows what it wrote, and replugging
             * for them loops on a desktop OS that writes to every volume it mounts. */
            uint32_t web_ms = s_web_activity_ms;
            uint32_t forced_ms = __atomic_load_n(&s_forced_req_ms, __ATOMIC_ACQUIRE);
            bool forced = forced_ms != 0;
            uint32_t req_ms = rp_replug_request(forced_ms, web_ms, s_replug_seen_web_ms);
            const char *why = forced ? "forced button" : "web change";

            bool auto_ok = s_set && s_set->auto_refresh;
            /* A volume that failed to re-mount is retried, but not every tick: each attempt is three f_mount calls
             * plus two CMD13s under sdcard_lock, and at TICK_MS 100 that would hold the disk against every READ10
             * ten times a second forever. Retry on the same 3 s floor as a normal re-mount. */
            remount_due = (!s_fs_ok && since_remount >= REMOUNT_MIN_MS) ||
                          (idle >= QUIET_MS && since_remount >= REMOUNT_MIN_MS && (auto_ok || forced));

            /* rp_replug applies the debounce and the idle rule (automatic policy) and the forced cap, so there is
             * one rule for both paths, and a machine that reads continuously cannot starve the button. */
            bool replug_due = req_ms &&
                rp_replug(now, req_ms, usb_msc_last_read_ms(), forced, auto_ok, s_last_replug_ms) == RP_RUN;
            /* "still waiting" is only true when the policy would ever let it run: with automatic replug off an
             * unforced change waits forever, and saying so once a second would be noise, not a diagnosis. */
            if (req_ms && !replug_due && (forced || auto_ok) &&
                (!s_wait_log_ms || (uint32_t)(now - s_wait_log_ms) >= 5000)) {
                s_wait_log_ms = now;
                ESP_LOGD(TAG, "replug (%s) waiting for a quiet bus: last READ10 %u ms ago, request %u ms ago",
                         why, (unsigned)since_last(now, &stamps[0], 1), (unsigned)(now - req_ms));
            }

            /* The re-mount drops FatFs's whole cached state without flushing it: never while a web operation
             * still holds the volume open. Both paths wait; the request stays armed. */
            uint32_t inflight = fs_inflight();
            if ((remount_due || replug_due) && inflight) {
                ESP_LOGD(TAG, "%u web operation(s) in flight: re-mount and replug deferred", (unsigned)inflight);
                remount_due = false;
                replug_due = false;
            }

            /* Re-mount first, then the VBUS cycle: the host must re-read a FAT this side has already re-read. A
             * re-mount that fails leaves the request armed and retries on the next tick, rather than taking the
             * disk away to show the host a disk whose caches were not refreshed. */
            if (remount_due || replug_due) {
                esp_err_t e = sdcard_remount();
                if (e == ESP_OK) {
                    if (!s_fs_ok) {
                        s_fs_ok = true;
                        status_set(false, true);
                        s_count_due = true;      /* the volume is readable again: show what is on it */
                        ESP_LOGI(TAG, "the volume is mounted again: /sd is usable");
                    }
                    s_last_remount_ms = now;
                    /* The machine saved over USB, behind FatFs's back, so no fs_* mutation told us: the files it
                     * wrote are counted from the volume the re-mount just re-read. Quiet-gated by the 3 s rule, so
                     * a long copy is counted once, when it ends, not every 5 s while it runs. */
                    uint32_t w = usb_msc_last_write_ms();
                    if (w && w != s_count_seen_write) s_count_due = true;
                    /* The listing now reflects what the host wrote: a list cursor from before may skip or repeat
                     * entries, so it becomes stale (design.md 7.1). Only after a host write, so an app paging
                     * through a folder is not restarted by mere reads. */
                    if (w != s_gen_seen_write) { s_gen_seen_write = w; s_generation++; }
                } else {
                    ESP_LOGD(TAG, "re-mount deferred: %s (retrying next tick)", esp_err_to_name(e));
                    replug_due = false;          /* and with it the cycle: see above */
                    /* A failed re-mount twice means the FATFS object is registered with fs_type == 0: every
                     * f_open/stat now returns EIO, so the UI must stop claiming the volume works. A card that is
                     * really gone is the presence poll's case (unmount + MSC_NO_MEDIUM); a card still in the slot
                     * is a filesystem failure and keeps MSC READY, because the medium did not go away. */
                    if (e != ESP_ERR_INVALID_STATE) {
                        if (!sdcard_present()) sd_gone();
                        else fs_broken();
                    }
                }
            }

            if (replug_due) {
                /* Record what this cycle covers *before* it starts: a mutation that lands during the hold is then
                 * still unseen, and the floor keeps it from taking the disk away again at once. */
                s_wait_log_ms = 0;
                if (forced) {
                    /* Clear only the request that ran: the web may have pressed the button during the hold, and
                     * that newer one must not be lost. It runs on the next tick, after the debounce. */
                    uint32_t expect = forced_ms;
                    __atomic_compare_exchange_n(&s_forced_req_ms, &expect, 0, false,
                                                __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
                }
                s_replug_seen_web_ms = web_ms;
                replug(why);
            }
        }

        /* Counting the volume, on this task only (a /api/status poll must never hold the card for a walk). It runs
         * when something changed and at most once per COUNT_MIN_MS, coalescing the burst of requests a folder
         * upload or delete produces into one walk; never on the 2 s presence poll, and never on a tick where the
         * re-mount above is due (still holding FatFs's stale directory window is exactly when a count would be
         * wrong). A request that lands on such a tick keeps its flag and is served ~100 ms later, after the mount. */
        if (s_sd_ok && !remount_due) {
            if (s_count_due && (!s_last_count_ms || (uint32_t)(now - s_last_count_ms) >= COUNT_MIN_MS)) {
                s_count_due = false;
                count_volume();
                s_last_count_ms = now;
            }
        }

        if ((int32_t)(now - next_sd) >= 0) {
            next_sd = now + SD_POLL_MS;
            if (s_sd_ok) {
                if (sdcard_present()) {
                    missed = 0;
                    /* A card swapped inside one poll interval reads as present, so the presence test alone would
                     * keep a FATFS object whose geometry belongs to the previous card (vol_status() cannot see a
                     * swap either: it never does I/O). Compare the boot sector's volume serial, re-read from the
                     * partition: the CID cannot serve here, it is filled once at sdmmc_card_init() and never
                     * refreshed. One 512-byte read every 2 s is the cost; a different serial is a removal+insert. */
                    uint32_t ser;
                    sdcard_lock();
                    ser = sdcard_volume_serial();
                    sdcard_unlock();
                    if (ser && s_serial && ser != s_serial) {
                        ESP_LOGW(TAG, "a different volume is in the slot (serial %08lx, was %08lx)",
                                 (unsigned long)ser, (unsigned long)s_serial);
                        sd_gone();
                    }
                } else if (++missed >= 2) {          /* one failed status poll is not a removal */
                    missed = 0;
                    sd_gone();
                }
            } else {
                sd_inserted();
            }
            /* No volume served from the slot: the app's card state (prepare or not) comes from this poll, never
             * from the protocol task (review-2 I10). */
            if (!s_sd_ok) card_prep_poll();
        }
        if (s_sd_ok) {
            uint32_t lr = usb_msc_last_read_ms();
            /* A volume that is present but not mounted is an error the LED must keep showing: without this the
             * green below (or the blue of a read) overwrites the red fs_broken() just set in the same pass, and
             * led_state()'s dedupe stops red from coming back. */
            if (!s_fs_ok) led_state(LED_RED);
            else led_state(lr && (uint32_t)(now - lr) < BLINK_MS ? LED_BLUE : LED_GREEN);
        }
    }
}

void refresh_close_data_files(void) {
    /* The catalog held open data files; the real FAT has none to close. Kept so fsops' hook and the web's calls
     * need not know that (Task 7 removes the hook). */
}

void refresh_start(const settings_t *s) {
    s_set = s;                                   /* auto_refresh gates the automatic replug, read-only */
    s_excl_done = xSemaphoreCreateBinary();      /* before the task: a writer may ask as soon as it runs */
    xTaskCreatePinnedToCore(refresh_task, "refresh", 8192, NULL, 4, &s_task, 0);
}
