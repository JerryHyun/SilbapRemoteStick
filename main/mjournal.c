/* See mjournal.h. */
#include "mjournal.h"
#include <string.h>

/* Header sector: "HLMJ" | version u8 (2) | count u8 | 2 spare | sequence u32 | home LBA u32 x MJ_CAP | pre-image
 * CRC-32 u32 x MJ_CAP | volume tag u32 | volume base u32 | crc32 u32 over everything before it and the count images.
 * The rest of the sector is zero. The volume tag is the CRC-32 of the volume's boot sector when the group was written:
 * a journal left on a card that was then re-formatted (or re-partitioned) elsewhere belongs to a volume that no
 * longer exists and is discarded, never written over the new one. The pre-images (each home sector as the card held
 * it before the group, kept after the images and covered by the CRC) tell a card changed elsewhere since the cut
 * (review-4 M1, review-5 MUST-1, mj_mount). The sequence makes
 * every header, and so its CRC, unique: the replay marker names the header it belongs to by that CRC. */
#define HDR_PRE_OFF (12 + 4 * MJ_CAP)
#define HDR_TAG_OFF (HDR_PRE_OFF + 4 * MJ_CAP)
#define HDR_BASE_OFF (HDR_TAG_OFF + 4)
#define HDR_CRC_OFF (HDR_BASE_OFF + 4)
#define MARK_LBA (s_dev.jlba + 1 + 2 * MJ_CAP)   /* the replay marker: "HLMR" | header CRC u32 | crc32 u32 */

static mj_dev_t s_dev;
static bool s_on;
static uint8_t s_img[MJ_CAP][512] __attribute__((aligned(4)));   /* the group, in the order first written */
static uint32_t s_lba[MJ_CAP];                                    /* device LBAs */
static uint32_t s_pre[MJ_CAP];                                    /* CRC-32 of each home before the group */
static uint8_t s_old[MJ_CAP][512] __attribute__((aligned(4)));   /* each home before the group (review-5 MUST-1) */
static uint32_t s_n, s_seq;
static uint32_t s_rn;                 /* a group whose home writes failed (its header valid): finished before anything else */
static uint8_t s_hdr[512] __attribute__((aligned(4)));
static uint8_t s_tmp[512] __attribute__((aligned(4)));

static uint32_t crc32(uint32_t c, const uint8_t *p, size_t n) {
    c = ~c;
    while (n--) { c ^= *p++; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u))); }
    return ~c;
}
static void put32(uint8_t *b, uint32_t v) { b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); b[2] = (uint8_t)(v >> 16); b[3] = (uint8_t)(v >> 24); }
static uint32_t get32(const uint8_t *b) { return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24; }
static bool in_journal(uint32_t lba) { return lba >= s_dev.jlba && lba < s_dev.jlba + MJ_SECTORS; }

void mj_attach(const mj_dev_t *d) { s_dev = *d; s_on = true; s_n = 0; s_rn = 0; }
void mj_detach(void) { s_on = false; s_n = 0; s_rn = 0; }
void mj_reset(void) { s_n = 0; s_rn = 0; }
bool mj_attached(void) { return s_on; }

static int dev_read(uint32_t lba, void *b, uint32_t n) { return s_dev.read(s_dev.ctx, lba, b, n) ? -1 : 0; }
static int dev_write(uint32_t lba, const void *b, uint32_t n) { return s_dev.write(s_dev.ctx, lba, b, n) ? -1 : 0; }
static int dev_sync(void) { return s_dev.sync(s_dev.ctx) ? -1 : 0; }

/* Steps 2 and 3 for the group in s_img/s_lba (also the replay). */
static int home_and_clear(uint32_t n) {
    int rc;
    for (uint32_t i = 0; i < n; i++)
        if ((rc = dev_write(s_lba[i], s_img[i], 1)) != 0) return rc;
    if ((rc = dev_sync()) != 0) return rc;
    memset(s_hdr, 0, sizeof s_hdr);
    if ((rc = dev_write(s_dev.jlba, s_hdr, 1)) != 0) return rc;
    return dev_sync();
}

int mj_flush(void) {
    if (!s_on) return 0;
    int rc;
    /* A journal still valid on the card (its replay failed half-way) is finished first: nothing may write a home
     * sector it covers before it, or a later replay would undo that write. */
    if (s_rn) {
        if ((rc = home_and_clear(s_rn)) != 0) return rc;
        s_rn = 0;
    }
    if (!s_n) return 0;
    /* the volume as it is now (its boot sector, read each time: the host may have re-formatted it over USB) */
    if ((rc = dev_read(s_dev.base, s_hdr, 1)) != 0) return rc;
    uint32_t tag = crc32(0, s_hdr, 512);
    /* 1. the images, then the header that makes them count */
    if ((rc = dev_write(s_dev.jlba + 1, s_img, s_n)) != 0) return rc;
    if ((rc = dev_write(s_dev.jlba + 1 + MJ_CAP, s_old, s_n)) != 0) return rc;
    memset(s_hdr, 0, sizeof s_hdr);
    memcpy(s_hdr, "HLMJ", 4);
    s_hdr[4] = 2;
    s_hdr[5] = (uint8_t)s_n;
    put32(s_hdr + 8, ++s_seq);
    for (uint32_t i = 0; i < s_n; i++) { put32(s_hdr + 12 + 4 * i, s_lba[i]); put32(s_hdr + HDR_PRE_OFF + 4 * i, s_pre[i]); }
    put32(s_hdr + HDR_TAG_OFF, tag);
    put32(s_hdr + HDR_BASE_OFF, s_dev.base);
    uint32_t c = crc32(0, s_hdr, HDR_CRC_OFF);
    c = crc32(c, &s_img[0][0], (size_t)s_n * 512);
    c = crc32(c, &s_old[0][0], (size_t)s_n * 512);
    put32(s_hdr + HDR_CRC_OFF, c);
    if ((rc = dev_write(s_dev.jlba, s_hdr, 1)) != 0) return rc;
    if ((rc = dev_sync()) != 0) return rc;
    /* 2, 3. A failure here leaves the header valid on the card: the group becomes the pending replay (s_rn), which
     * reads see and which is finished before any new image is accepted, so the image area is never reused while that
     * header still names it (review-4 S1). The replay at the next mount would write it too. */
    uint32_t n = s_n;
    s_n = 0;
    if ((rc = home_and_clear(n)) != 0) { s_rn = n; return rc; }
    return 0;
}

int mj_read(uint32_t lba, void *buf, uint32_t n) {
    if (!s_on) return -1;
    int rc = dev_read(lba + s_dev.base, buf, n);
    if (rc) return rc;
    uint32_t k = s_n ? s_n : s_rn;                                  /* the open group, or the pending replay */
    for (uint32_t i = 0; i < k; i++) {
        uint32_t rel = s_lba[i] - s_dev.base;
        if (rel >= lba && rel - lba < n) memcpy((uint8_t *)buf + 512 * (rel - lba), s_img[i], 512);
    }
    return 0;
}

int mj_write(uint32_t lba, const void *buf, uint32_t n) {
    if (!s_on) return -1;
    int rc;
    if (n != 1) {
        /* file data or a cluster being zeroed: after everything issued before it, and not journaled */
        if ((rc = mj_flush()) != 0) return rc;
        return dev_write(lba + s_dev.base, buf, n);
    }
    uint32_t a = lba + s_dev.base;
    if (in_journal(a)) return -1;                                   /* never: the journal is outside the volume */
    if (s_rn && (rc = mj_flush()) != 0) return rc;                  /* s_img still holds the replay */
    for (uint32_t i = 0; i < s_n; i++)
        if (s_lba[i] == a) { memcpy(s_img[i], buf, 512); return 0; }
    if (s_n == MJ_CAP && (rc = mj_flush()) != 0) return rc;
    if ((rc = dev_read(a, s_tmp, 1)) != 0) return rc;               /* the pre-image, once per group (M1) */
    s_pre[s_n] = crc32(0, s_tmp, 512);
    memcpy(s_old[s_n], s_tmp, 512);
    s_lba[s_n] = a;
    memcpy(s_img[s_n], buf, 512);
    s_n++;
    return 0;
}

/* The homes as a cut of this group can leave them: written in order, so a prefix holds its images, one sector is new
 * bytes up to some byte and old after it, or all 0x00 or 0xFF (the one the cut tore), and the rest hold their
 * pre-images. Anything else was written by someone else since the cut (a PC, an older firmware). An unreadable home
 * counts as the torn one. */
static bool homes_as_cut_left_them(uint32_t n) {
    bool past = false;
    for (uint32_t i = 0; i < n; i++) {
        bool ok = dev_read(s_lba[i], s_tmp, 1) == 0;
        if (past) { if (!ok || memcmp(s_tmp, s_old[i], 512)) return false; continue; }
        if (ok && !memcmp(s_tmp, s_img[i], 512)) continue;
        past = true;                                 /* the sector the cut fell on: new bytes up to a point, old after */
        if (!ok) continue;
        int k = 0; while (k < 512 && s_tmp[k] == s_img[i][k]) k++;
        if (!memcmp(s_tmp + k, s_old[i] + k, 512 - k)) continue;
        bool u0 = true, uf = true;
        for (int j = 0; j < 512; j++) { u0 = u0 && s_tmp[j] == 0; uf = uf && s_tmp[j] == 0xFF; }
        if (!u0 && !uf) return false;
    }
    return true;
}

static int discard(void) {
    int rc;
    memset(s_hdr, 0, sizeof s_hdr);
    if ((rc = dev_write(s_dev.jlba, s_hdr, 1)) != 0 || (rc = dev_sync()) != 0) return rc;
    return 0;
}

int mj_mount(void) {
    if (!s_on) return 0;
    int rc;
    if ((rc = mj_flush()) != 0) return rc;
    if ((rc = dev_read(s_dev.jlba, s_hdr, 1)) != 0) return rc;
    uint32_t n = s_hdr[5];
    if (memcmp(s_hdr, "HLMJ", 4) || s_hdr[4] != 2 || n == 0 || n > MJ_CAP) return 0;
    for (uint32_t i = 0; i < n; i++) {
        s_lba[i] = get32(s_hdr + 12 + 4 * i);
        s_pre[i] = get32(s_hdr + HDR_PRE_OFF + 4 * i);
        if (in_journal(s_lba[i])) return 0;                          /* not a header this layer wrote */
    }
    uint32_t want = get32(s_hdr + HDR_CRC_OFF);
    if ((rc = dev_read(s_dev.jlba + 1, s_img, n)) != 0) return rc;
    if ((rc = dev_read(s_dev.jlba + 1 + MJ_CAP, s_old, n)) != 0) return rc;
    uint32_t c = crc32(0, s_hdr, HDR_CRC_OFF);
    c = crc32(c, &s_img[0][0], (size_t)n * 512);
    c = crc32(c, &s_old[0][0], (size_t)n * 512);
    if (c != want) return 0;                                         /* torn or never finished: the group never happened */
    s_seq = get32(s_hdr + 8);
    /* Is it this volume? Its boot sector as the group found it. (A group that rewrites the boot sector itself, which
     * FatFs never does outside f_mkfs, is trusted on the base alone: its own write may be the torn one.) */
    uint32_t tag = get32(s_hdr + HDR_TAG_OFF), base = get32(s_hdr + HDR_BASE_OFF);
    if ((rc = dev_read(s_dev.base, s_tmp, 1)) != 0) return rc;
    bool same = base == s_dev.base && crc32(0, s_tmp, 512) == tag;
    for (uint32_t i = 0; i < n && !same; i++)
        if (s_lba[i] == s_dev.base) same = base == s_dev.base;
    if (!same) return (rc = discard()) != 0 ? rc : 2;               /* another volume now: drop it for good */
    /* Is the card as the cut left it (review-4 M1)? A replay that was itself cut has rewritten a prefix again and is
     * not checked twice: the marker, written before its first home write, says this header passed the check. */
    if ((rc = dev_read(MARK_LBA, s_tmp, 1)) != 0) return rc;
    bool marked = !memcmp(s_tmp, "HLMR", 4) && get32(s_tmp + 4) == want && get32(s_tmp + 8) == crc32(0, s_tmp, 8);
    if (!marked) {
        if (!homes_as_cut_left_them(n)) return (rc = discard()) != 0 ? rc : 3;   /* changed elsewhere: leave it be */
        memset(s_tmp, 0, sizeof s_tmp);
        memcpy(s_tmp, "HLMR", 4);
        put32(s_tmp + 4, want);
        put32(s_tmp + 8, crc32(0, s_tmp, 8));
        if ((rc = dev_write(MARK_LBA, s_tmp, 1)) != 0 || (rc = dev_sync()) != 0) return rc;
    }
    if ((rc = home_and_clear(n)) != 0) { s_rn = n; return rc; }   /* kept: mj_flush finishes it */
    return 1;
}
