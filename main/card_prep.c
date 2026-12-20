/* Card preparation and the read test on the device (design.md 5.6, stage 5; layout in card_layout.c). */
#include <stdlib.h>
#include <string.h>
#include "applink_dev.h"
#include "card_prep.h"
#include "diag.h"
#include "card_layout.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "fsops.h"
#include "refresh.h"
#include "sdcard.h"
#include "store_fs.h"
#include "usb_msc.h"

static const char *TAG = "cardprep";

#define ZERO_CHUNK 64u                       /* sectors per zero write: 32 KiB */
#define LABEL      "HOOPLOOP   "

static card_class_t s_class;                 /* last classification (raw read) */
static uint32_t s_class_ms;
static volatile uint32_t s_class_sectors;    /* the raw card's size at the last classification (512-byte units) */
static volatile int8_t s_prep_profile = -1;   /* the profile being written while CARD_PREPARE runs, else -1 */
static uint32_t s_read_test_start;
static uint8_t s_read_test;                  /* 0 idle/running, 1 read, 2 not read */

/* look: the card was not mounted; erase: the person confirmed. Without erase nothing that may hold data is formatted. */
typedef struct { int profile; uint32_t confirm_mib; bool look, erase; esp_err_t why; } prep_t;

static int read_sector(void *card, uint32_t lba, uint8_t out[512]) { return sdmmc_read_sectors(card, out, lba, 1) != ESP_OK; }

/* ctx != NULL: the card is the mounted one, whose volume failed. A sector that cannot be read then says nothing about
 * the card's type, so it stays FS_BROKEN instead of becoming UNREADABLE (which offers to format). */
static esp_err_t classify_fn(sdmmc_card_t *card, void *ctx) {
    uint8_t *s0 = heap_caps_malloc(1024, MALLOC_CAP_DMA);
    if (!s0) return ESP_ERR_NO_MEM;
    /* csd.capacity is an int in IDF: read it as unsigned so cards over 1 TiB do not go negative (review M10) */
    uint64_t bytes = (uint64_t)(uint32_t)card->csd.capacity * card->csd.sector_size;
    esp_err_t e = sdmmc_read_sectors(card, s0, 0, 1);
    uint32_t vlba;
    const uint8_t *vbr = NULL;
    if (e == ESP_OK && card_vbr_lba(s0, &vlba) && sdmmc_read_sectors(card, s0 + 512, vlba, 1) == ESP_OK) vbr = s0 + 512;
    s_class_sectors = (uint32_t)(bytes / 512u);
    if (e == ESP_OK) card_classify(s0, vbr, bytes, &s_class);
    else s_class.state = ctx ? CARD_FS_BROKEN : CARD_UNREADABLE;
    free(s0);
    return ESP_OK;
}

/* A card the stick did not mount: files in a FAT/exFAT root, or anything that is not a blank card (NTFS, GPT with
 * data, unknown content) counts as holding data the person has not agreed to lose. */
static bool unmounted_holds_data(sdmmc_card_t *card, uint8_t *buf, uint32_t sectors) {
    int r = card_root_has_files(read_sector, card, buf);
    return r == 1 || (r == 2 && !card_blank(read_sector, card, sectors, buf));
}

static esp_err_t prep_fn(sdmmc_card_t *card, void *ctx) {
    prep_t *p = ctx;
    uint64_t sectors = (uint64_t)(uint32_t)card->csd.capacity * (card->csd.sector_size / 512u);
    if ((uint32_t)(sectors * 512u >> 20) != p->confirm_mib) { p->why = ESP_ERR_INVALID_SIZE; return ESP_OK; }
    card_plan_t plan;
    card_write_t w[CARD_WRITES_MAX];
    int n;
    if (card_plan(p->profile, sectors, &plan) != 0 || (n = card_write_list(&plan, w, CARD_WRITES_MAX)) < 0) {
        p->why = ESP_ERR_INVALID_ARG;
        return ESP_OK;
    }
    uint8_t *buf = heap_caps_calloc(ZERO_CHUNK, 512, MALLOC_CAP_DMA);
    if (!buf) { p->why = ESP_ERR_NO_MEM; return ESP_OK; }
    /* a card the stick did not mount was never counted: without the erase confirmation never format one that holds
     * files or is not blank (review-5 MUST-2) */
    if (!p->erase && (sdmmc_read_sectors(card, buf, 0, 1) != ESP_OK || card_other_partitions(buf) ||
                      (p->look && unmounted_holds_data(card, buf, (uint32_t)sectors)))) {
        free(buf);
        p->why = ESP_ERR_INVALID_STATE;
        return ESP_OK;
    }
    esp_err_t e = ESP_OK;
    uint32_t serial = esp_random();
    for (int i = 0; i < n && e == ESP_OK; i++) {
        if (w[i].kind == CARD_W_ZERO) {
            memset(buf, 0, ZERO_CHUNK * 512);
            for (uint32_t off = 0; off < w[i].count && e == ESP_OK; off += ZERO_CHUNK) {
                uint32_t k = w[i].count - off < ZERO_CHUNK ? w[i].count - off : ZERO_CHUNK;
                e = sdmmc_write_sectors(card, buf, w[i].lba + off, k);
            }
            continue;
        }
        memset(buf, 0, 512);
        switch (w[i].kind) {
        case CARD_W_MBR:           card_mbr(&plan, esp_random(), buf); break;
        case CARD_W_VBR:
        case CARD_W_VBR_BACKUP:    card_vbr(&plan, serial, LABEL, buf); break;
        case CARD_W_FSINFO:
        case CARD_W_FSINFO_BACKUP: card_fsinfo(&plan, buf); break;
        case CARD_W_FAT_FIRST:     card_fat_first_sector(&plan, buf); break;
        case CARD_W_ROOT_FIRST:    card_root_first_sector(&plan, LABEL, buf); break;
        default: break;
        }
        e = sdmmc_write_sectors(card, buf, w[i].lba, 1);
    }
    free(buf);
    p->why = e;
    ESP_LOGW(TAG, "prepared profile %d: %lu sectors at lba %lu: %s", p->profile, (unsigned long)plan.part_sectors,
             (unsigned long)plan.part_lba, esp_err_to_name(e));
    return ESP_OK;
}

static proto_result_t prepare(void *ctx, uint8_t profile, uint32_t confirm_mib, bool erase, pc_exists_t *ex) {
    (void)ctx;
    refresh_status_t st;
    refresh_status(&st);
    bool claimed = false;
    if (st.sd_ok) {                              /* the machine sees a disk, usable or not: unplug it first (I3) */
        dg_result_t g = refresh_exclusive_begin_prep();
        if (g != DG_GO) return g == DG_BUSY_HOST ? PR_BUSY_MACHINE : g == DG_BUSY_WRITER ? PR_BUSY_OTHER_DEVICE
                                                                                         : PR_BUSY_STICK;
        claimed = true;
        refresh_status(&st);                     /* counted just now, with the host away (review-4 S5) */
        if (st.fs_ok && (st.files || st.dirs || st.partial) && !erase) {   /* never erase what the person did not confirm */
            ex->files = st.files; ex->dirs = st.dirs;
            ex->flags = (st.files + st.dirs >= CNT_MAX_ENTRIES ? PC_EXISTS_OR_MORE : 0) |
                        (st.partial ? PC_EXISTS_UNKNOWN : 0);
            refresh_exclusive_end();
            return PR_EXISTS;
        }
    }
    prep_t p = { .profile = profile, .confirm_mib = confirm_mib, .look = !st.fs_ok, .erase = erase, .why = ESP_FAIL };
    s_prep_profile = (int8_t)profile;
    esp_err_t e = sdcard_raw_prepare(prep_fn, &p);
    s_prep_profile = -1;
    proto_result_t rc = PR_OK;
    if (e != ESP_OK) rc = PR_CARD_ERROR;
    else if (p.why == ESP_ERR_INVALID_SIZE) rc = PR_BAD_FRAME;      /* the confirmation did not match the card */
    else if (p.why == ESP_ERR_INVALID_STATE) { rc = PR_EXISTS; ex->flags = PC_EXISTS_UNKNOWN; }   /* unmounted, files in root */
    else if (p.why != ESP_OK) rc = PR_CARD_ERROR;
    if (sdcard_mount() == ESP_OK) {
        sdcard_lock(); refresh_prepare_sd(); sdcard_unlock();      /* EMB/Embf and the stick's folder */
        usb_msc_set_volume(sdcard_volume());
    }
    s_class_ms = 0;
    if (claimed) refresh_exclusive_end();        /* re-mount, then plug in: the machine sees the new disk */
    return rc;
}

static proto_result_t info(void *ctx, uint64_t *card_bytes, uint64_t *exposed, uint8_t *profile) {
    (void)ctx;
    sdmmc_card_t *c = sdcard_card();
    const card_vol_t *v = sdcard_volume();
    *card_bytes = c ? (uint64_t)(uint32_t)c->csd.capacity * c->csd.sector_size : 0;
    *exposed = v ? (uint64_t)v->sectors * 512u : 0;
    *profile = s_class.profile >= 0 ? (uint8_t)s_class.profile : 0;
    return PR_OK;
}

/* READ_TEST: after the app asked the person to open the machine's USB list, did the machine read past the root
 * directory? (card_rt_result: enumeration reads do not count; review I6.) */
static uint8_t read_test(void *ctx, bool start) {
    (void)ctx;
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    if (start) {
        uint32_t data_lba, spc;
        if (sdcard_data_area(&data_lba, &spc) != ESP_OK) { s_read_test = 2; return 2; }   /* nothing to read */
        usb_msc_watch_lba(card_rt_watch_lba(data_lba, spc));
        s_read_test_start = now;
        s_read_test = 0;
        return 0;
    }
    if (s_read_test == 0) s_read_test = card_rt_result(s_read_test_start, now, usb_msc_deep_read_ms());
    return s_read_test;
}

/* The card state for the protocol (rule in card_state_report): a usable volume is OK; otherwise the raw card's last
 * classification, made by card_prep_poll (card not mounted) or card_prep_classify_mounted (volume gone bad) on the refresh task (review-2 I10: this used to probe the card from the protocol task every
 * 5 s with no card in, stalling frames for the probe's duration). */
uint8_t card_prep_state(void) {
    refresh_status_t st;
    refresh_status(&st);
    return card_state_report(st.sd_ok, st.fs_ok, s_class.state);
}

void card_prep_classify_mounted(void) {
    static const bool mounted = true;
    (void)sdcard_with_card(classify_fn, (void *)&mounted);
}

void card_prep_poll(void) {
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    if (s_class_ms == 0 || now - s_class_ms > 5000) {
        s_class_ms = now ? now : 1;
        esp_err_t e = sdcard_raw(classify_fn, NULL);
        if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) { s_class.state = CARD_NO_CARD; s_class_sectors = 0; }   /* INVALID_STATE: refresh is
                                                                                         * mounting it; keep the last */
    }
}

void card_prep_services(pc_store_t *s) {
    s->card_prepare = prepare;
    s->card_info = info;
    s->read_test = read_test;
    store_fs_set_card_state(card_prep_state);
    s->diag = diag_format;
}

/* For the LCD (no card access): the card's size in bytes, 0 when unknown (the mounted card's CSD, else the raw card
 * the refresh task classified last), and the profile CARD_PREPARE is writing (-1 when none). */
uint64_t card_prep_card_bytes(void) {
    sdmmc_card_t *c = sdcard_card();
    if (c) return (uint64_t)(uint32_t)c->csd.capacity * c->csd.sector_size;
    return (uint64_t)s_class_sectors * 512u;
}
int card_prep_profile_running(void) { return s_prep_profile; }
