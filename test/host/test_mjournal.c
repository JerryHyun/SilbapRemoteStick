/* The metadata journal (main/mjournal.c) on its own: a group is all-or-nothing across a cut or a tear at every
 * device write, groups land in order, a multi-sector write never overtakes metadata issued before it, and a replay
 * that failed half-way is finished before anything else is written. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mjournal.h"
#include "t.h"

#define DEV 2048u
#define BASE 100u
#define JL 10u
static uint8_t s_dev[DEV][512];
static long s_writes, s_cut = -1, s_fail = -1;
static int s_tear;          /* 0 none, 1 half, 2 0xFF, 3 0x00, 4 split at byte 100 (no model lists it: review-5) */
static bool s_dead;
static long s_order[4096];
static int s_no;

static int d_read(void *c, uint32_t lba, void *b, uint32_t n) {
    (void)c;
    if (s_dead || lba + n > DEV) return -1;
    memcpy(b, s_dev[lba], 512u * n);
    return 0;
}
static int d_write(void *c, uint32_t lba, const void *b, uint32_t n) {
    (void)c;
    if (s_dead || lba + n > DEV) return -1;
    for (uint32_t i = 0; i < n; i++) {
        if (s_fail >= 0 && s_writes == s_fail) { s_fail = -1; s_writes++; return -1; }
        if (s_cut >= 0 && s_writes >= s_cut) {
            if (s_tear == 1 || s_tear == 4) memcpy(s_dev[lba + i], (const uint8_t *)b + 512 * i, s_tear == 1 ? 256 : 100);
            else if (s_tear) memset(s_dev[lba + i], s_tear == 2 ? 0xFF : 0, 512);
            s_dead = true;
            return -1;
        }
        memcpy(s_dev[lba + i], (const uint8_t *)b + 512 * i, 512);
        if (s_no < 4096) s_order[s_no++] = lba + i;
        s_writes++;
    }
    return 0;
}
static int d_sync(void *c) { (void)c; return s_dead ? -1 : 0; }
static void boot(void) {
    s_dead = false; s_cut = -1; s_tear = 0; s_fail = -1;
    mj_dev_t d = { d_read, d_write, d_sync, NULL, BASE, JL };
    mj_reset();
    mj_attach(&d);
}
static void sec(uint8_t *b, int v) { memset(b, v, 512); }

/* One group of five metadata sectors over old contents 0x11; new contents 0x22..0x26. */
static const uint32_t LB[5] = { 0, 1, 7, 300, 301 };
static void group(void) {
    uint8_t b[512];
    for (int i = 0; i < 5; i++) { sec(b, 0x22 + i); mj_write(LB[i], b, 1); }
    mj_flush();
}
static int state(void) {   /* 0 all old, 1 all new, -1 mixed or torn */
    int old = 0, nw = 0;
    for (int i = 0; i < 5; i++) {
        uint8_t *s = s_dev[BASE + LB[i]];
        bool o = true, n = true;
        for (int k = 0; k < 512; k++) { o = o && s[k] == 0x11; n = n && s[k] == 0x22 + i; }
        old += o; nw += n;
    }
    return old == 5 ? 0 : nw == 5 ? 1 : -1;
}

static void test_atomic_group(void) {
    long total;
    memset(s_dev, 0, sizeof s_dev);
    for (int i = 0; i < 5; i++) sec(s_dev[BASE + LB[i]], 0x11);
    static uint8_t base[DEV][512];
    memcpy(base, s_dev, sizeof s_dev);
    boot(); s_writes = 0; group(); total = s_writes;
    T_EQ_INT(state(), 1);
    T_CHECK(total >= 2 * 5 + 2);                                     /* images + header + homes + clear */
    for (int tear = 0; tear <= 4; tear++) {
        for (long k = 0; k <= total; k++) {
            memcpy(s_dev, base, sizeof s_dev);
            boot(); s_writes = 0; s_tear = tear; s_cut = k;
            group();
            /* power back: the next mount replays (and is itself cut at each of its writes, then mounted again) */
            static uint8_t after[DEV][512];
            memcpy(after, s_dev, sizeof s_dev);
            boot(); s_writes = 0;
            T_CHECK(mj_mount() >= 0);
            long rw = s_writes;
            int st = state();
            T_CHECK(st == 0 || st == 1);
            if (k >= total) T_EQ_INT(st, 1);
            for (long j = 0; j < rw; j++) {
                memcpy(s_dev, after, sizeof s_dev);
                boot(); s_writes = 0; s_tear = tear; s_cut = j;
                (void)mj_mount();
                boot();
                T_CHECK(mj_mount() >= 0);
                T_EQ_INT(state(), st);                               /* the same outcome as the uncut replay */
            }
        }
    }
}

static void test_order(void) {
    memset(s_dev, 0, sizeof s_dev);
    boot(); s_no = 0;
    uint8_t b[512], big[4 * 512];
    sec(b, 1); mj_write(5, b, 1);                                    /* metadata: held */
    T_EQ_INT(s_no, 0);
    uint8_t r[512];
    T_EQ_INT(mj_read(5, r, 1), 0);
    T_EQ_INT(r[0], 1);                                               /* served from the group */
    memset(big, 2, sizeof big);
    mj_write(50, big, 4);                                            /* data: the group goes first */
    bool meta_first = false;
    for (int i = 0; i < s_no; i++) { if (s_order[i] == BASE + 5) { meta_first = true; break; } if (s_order[i] == BASE + 50) break; }
    T_CHECK(meta_first);
    T_EQ_INT(s_dev[BASE + 5][0], 1);
    /* a full group commits by itself and later writes to a held sector replace its image */
    for (uint32_t i = 0; i < MJ_CAP + 3; i++) { sec(b, (int)i); mj_write(600 + i, b, 1); }
    sec(b, 0x77); mj_write(600 + MJ_CAP + 1, b, 1);
    mj_flush();
    T_EQ_INT(s_dev[BASE + 600][0], 0);
    T_EQ_INT(s_dev[BASE + 600 + MJ_CAP + 1][0], 0x77);
    uint8_t h[512];
    d_read(NULL, JL, h, 1);
    T_CHECK(memcmp(h, "HLMJ", 4) != 0);                              /* cleared */
}

static void test_failed_replay_first(void) {
    memset(s_dev, 0, sizeof s_dev);
    for (int i = 0; i < 5; i++) sec(s_dev[BASE + LB[i]], 0x11);
    /* a group whose home writes were cut: the header is valid */
    boot(); s_writes = 0; s_cut = 5 + 5 + 1 + 2;                     /* images, pre-images, header, two homes */
    group();
    /* the replay fails at its second home write */
    boot(); s_writes = 0; s_fail = 1;
    T_CHECK(mj_mount() < 0);
    /* the host writes one of those sectors through the raw path: flush first, then its write */
    T_EQ_INT(mj_flush(), 0);
    sec(s_dev[BASE + LB[0]], 0x99);                                  /* the host's write lands after the replay */
    boot();
    T_EQ_INT(mj_mount(), 0);                                         /* nothing left to replay over it */
    T_EQ_INT(s_dev[BASE + LB[0]][0], 0x99);
    T_EQ_INT(s_dev[BASE + LB[4]][0], 0x26);
}

/* A journal left by a cut, then the card re-formatted elsewhere: the new volume's boot sector differs, so the journal
 * is discarded, never written over the new file system (and cleared, so it never comes back). */
static void test_foreign_volume(void) {
    memset(s_dev, 0, sizeof s_dev);
    sec(s_dev[BASE], 0x55);                                          /* the volume's boot sector */
    for (int i = 0; i < 5; i++) sec(s_dev[BASE + LB[i] + 10], 0x11);
    boot(); s_writes = 0; s_cut = 5 + 5 + 1 + 1;                     /* images, pre-images, header, one home: valid */
    uint8_t b[512];
    for (int i = 0; i < 5; i++) { sec(b, 0x22 + i); mj_write(LB[i] + 10, b, 1); }
    mj_flush();
    memset(s_dev[BASE], 0x66, 512);                                  /* re-formatted on a PC */
    for (int i = 0; i < 5; i++) sec(s_dev[BASE + LB[i] + 10], 0x33);
    boot();
    T_EQ_INT(mj_mount(), 2);
    for (int i = 0; i < 5; i++) T_EQ_INT(s_dev[BASE + LB[i] + 10][0], 0x33);
    boot();
    T_EQ_INT(mj_mount(), 0);
    /* the same cut on the same volume is replayed */
    memset(s_dev, 0, sizeof s_dev);
    sec(s_dev[BASE], 0x55);
    boot(); s_writes = 0; s_cut = 5 + 5 + 1 + 1;
    for (int i = 0; i < 5; i++) { sec(b, 0x22 + i); mj_write(LB[i] + 10, b, 1); }
    mj_flush();
    boot();
    T_EQ_INT(mj_mount(), 1);
    for (int i = 0; i < 5; i++) T_EQ_INT(s_dev[BASE + LB[i] + 10][0], 0x22 + i);
}

/* Review-4 M1: a cut leaves a valid header, then another computer changes a home sector before the next mount here.
 * The stale group must not be written over that change: the journal is discarded (3) and the card left as it is. */
static void cut_with_header(void) {
    memset(s_dev, 0, sizeof s_dev);
    for (int i = 0; i < 5; i++) sec(s_dev[BASE + LB[i]], 0x11);
    boot(); s_writes = 0; s_cut = 5 + 5 + 1 + 2;                     /* images, pre-images, header, two homes: valid */
    group();
}
static void test_changed_elsewhere(void) {
    cut_with_header();
    sec(s_dev[BASE + LB[3]], 0x5C);                                  /* a PC rewrote a sector the cut had not reached */
    boot();
    T_EQ_INT(mj_mount(), 3);
    T_EQ_INT(s_dev[BASE + LB[3]][0], 0x5C);
    T_EQ_INT(s_dev[BASE + LB[2]][0], 0x11);                          /* nothing of the stale group was written */
    boot();
    T_EQ_INT(mj_mount(), 0);                                         /* and it never comes back */
    /* a PC change to a sector the cut had already written home: also seen */
    cut_with_header();
    sec(s_dev[BASE + LB[0]], 0x5C);
    boot();
    T_EQ_INT(mj_mount(), 3);
    T_EQ_INT(s_dev[BASE + LB[0]][0], 0x5C);
    /* untouched since the cut: replayed as before */
    cut_with_header();
    boot();
    T_EQ_INT(mj_mount(), 1);
    T_EQ_INT(state(), 1);
}
/* Review-5 MUST-1: a group of ONE sector (the folder sector of a rename, a hide, an unlink) left with its header, then
 * a PC rewrites that very sector. Its home is the boundary sector, so a check of the sectors after it sees nothing; the
 * kept pre-image does: the sector is neither new up to a byte and old after it, nor erased. Discarded, left as is. */
static void test_one_sector_changed_elsewhere(void) {
    for (int pc = 0; pc < 2; pc++) {
        memset(s_dev, 0, sizeof s_dev);
        sec(s_dev[BASE + 7], 0x11);
        boot(); s_writes = 0; s_cut = 1 + 1 + 1 + pc;                /* image, pre-image, header (+ its home): valid */
        uint8_t b[512];
        sec(b, 0x22); mj_write(7, b, 1);
        mj_flush();
        memset(s_dev[BASE + 7] + 40, 0x5C, 32);                      /* the PC's entry in that folder sector */
        boot();
        T_EQ_INT(mj_mount(), 3);
        T_EQ_INT(s_dev[BASE + 7][40], 0x5C);
        boot();
        T_EQ_INT(mj_mount(), 0);
    }
}
/* A replay that is itself cut has rewritten a prefix of the homes again: the next mount finishes it (the marker says
 * the card already passed the check), at every cut and tear of the replay. */
static void test_replay_cut_again(void) {
    for (int tear = 0; tear <= 4; tear++)
        for (long k = 0; k < 9; k++) {
            cut_with_header();
            boot(); s_writes = 0; s_cut = k; s_tear = tear;
            (void)mj_mount();
            boot();
            T_CHECK(mj_mount() >= 0);
            if (state() != 1) printf("  tear %d replay cut at %ld: state %d\n", tear, k, state());
            T_EQ_INT(state(), 1);
        }
}

/* Review-4 S1: a home write fails (a card error), the group's header stays valid; FatFs then rewrites a sector of that
 * group, and the next flush must not reuse the image area while the old header still names it. A cut at any write
 * of that next flush leaves either the old contents, the first group, or both groups, never a mix. */
static void test_write_error_then_cut(void) {
    int mixed = 0;
    for (long k = 0; k < 10; k++) {
        memset(s_dev, 0, sizeof s_dev);
        sec(s_dev[BASE + 0], 0x11); sec(s_dev[BASE + 1], 0x11);
        boot(); s_writes = 0;
        uint8_t b[512];
        sec(b, 0x22); mj_write(0, b, 1);
        sec(b, 0x33); mj_write(1, b, 1);
        s_fail = 6;                                  /* images (2), pre-images (2), header, A home; B's home fails */
        T_CHECK(mj_flush() < 0);
        uint8_t r[512];
        T_EQ_INT(mj_read(1, r, 1), 0);
        T_EQ_INT(r[0], 0x33);                                        /* the pending group is what reads see */
        sec(b, 0x44); mj_write(0, b, 1);                             /* FatFs goes on: A again */
        s_writes = 0; s_cut = k;
        (void)mj_flush();
        boot();
        T_CHECK(mj_mount() >= 0);
        int A = s_dev[BASE][0], B = s_dev[BASE + 1][0];
        bool ok = (A == 0x11 && B == 0x11) || (A == 0x22 && B == 0x33) || (A == 0x44 && B == 0x33);
        if (!ok) { mixed++; printf("  cut at %ld of the retry: A %02x B %02x\n", k, A, B); }
    }
    T_EQ_INT(mixed, 0);
}

int main(void) {
    T_RUN(test_foreign_volume);
    T_RUN(test_atomic_group);
    T_RUN(test_order);
    T_RUN(test_failed_replay_first);
    T_RUN(test_changed_elsewhere);
    T_RUN(test_one_sector_changed_elsewhere);
    T_RUN(test_replay_cut_again);
    T_RUN(test_write_error_then_cut);
    T_DONE();
}
