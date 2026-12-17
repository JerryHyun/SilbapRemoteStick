#include <string.h>
#include "t.h"
#include "xfer.h"

static uint8_t file[10000];
static void fill(void) { for (size_t i = 0; i < sizeof file; i++) file[i] = (uint8_t)(i * 31 + 7); }

/* Sends the file in chunks; returns what the receiver "wrote" as one buffer and checks it equals the file. */
static void test_in_order(void) {
    fill();
    xfer_t x; xfer_begin(&x, 1, sizeof file, pf_crc32(0, file, sizeof file), 0);
    static uint8_t got[sizeof file]; uint32_t w = 0; int acks = 0;
    for (uint32_t off = 0; off < sizeof file; off += 177) {
        uint32_t n = sizeof file - off < 177 ? sizeof file - off : 177, to, tn;
        T_EQ_INT(xfer_chunk(&x, off, file + off, n, off, &to, &tn), XC_TAKE);
        T_EQ_INT(to, w); memcpy(got + to, file + off + (to - off), tn); w += tn;
        if (xfer_ack_due(&x, false)) acks++;
    }
    T_EQ_INT(w, sizeof file); T_CHECK(!memcmp(got, file, sizeof file));
    T_EQ_INT(x.state, XS_COMPLETE); T_EQ_INT(xfer_check(&x), PR_OK); T_EQ_INT(xfer_percent(&x), 100);
    T_EQ_INT(acks, 3);                                                 /* 4096, 8192, and the end */
}

static void test_dup_gap_overlap(void) {
    fill();
    xfer_t x; xfer_begin(&x, 1, 1000, pf_crc32(0, file, 1000), 0);
    uint32_t to = 0, tn = 0;
    T_EQ_INT(xfer_chunk(&x, 0, file, 100, 1, &to, &tn), XC_TAKE);
    T_EQ_INT(xfer_chunk(&x, 0, file, 100, 2, &to, &tn), XC_DUP);
    T_EQ_INT(xfer_chunk(&x, 50, file + 50, 50, 2, &to, &tn), XC_DUP);
    T_EQ_INT(xfer_chunk(&x, 300, file + 300, 100, 3, &to, &tn), XC_GAP);
    T_CHECK(xfer_ack_due(&x, true)); T_EQ_INT(x.acked, 100);           /* tells the sender where to resume */
    T_EQ_INT(xfer_chunk(&x, 50, file + 50, 150, 4, &to, &tn), XC_TAKE);/* overlapping: only the new part */
    T_EQ_INT(to, 100); T_EQ_INT(tn, 100); T_EQ_INT(x.have, 200);
    T_EQ_INT(xfer_check(&x), PR_XFER_INCOMPLETE);
    T_EQ_INT(xfer_chunk(&x, 200, file + 200, 801, 5, &to, &tn), XC_TOO_LONG);
    T_EQ_INT(xfer_chunk(&x, 200, file + 200, 800, 5, &to, &tn), XC_TAKE);
    T_EQ_INT(xfer_check(&x), PR_OK);
    T_EQ_INT(xfer_chunk(&x, 0, file, 1, 6, &to, &tn), XC_NOT_RECEIVING);
}

static void test_crc_mismatch(void) {
    fill();
    xfer_t x; xfer_begin(&x, 1, 100, pf_crc32(0, file, 100), 0);
    uint8_t bad[100]; memcpy(bad, file, 100); bad[57] ^= 1;
    uint32_t to, tn;
    T_EQ_INT(xfer_chunk(&x, 0, bad, 100, 1, &to, &tn), XC_TAKE);
    T_EQ_INT(xfer_check(&x), PR_CRC_MISMATCH);
}

/* 10 s without new bytes ends the transfer (the disk goes back to the machine); new bytes keep it alive. */
static void test_idle_timeout(void) {
    xfer_t x; xfer_begin(&x, 1, 100, 0, 0xFFFFF000u);
    T_CHECK(!xfer_expired(&x, 0xFFFFF000u + XFER_IDLE_MS - 1));
    uint32_t to, tn;
    T_EQ_INT(xfer_chunk(&x, 0, file, 10, 0xFFFFF000u + 5000, &to, &tn), XC_TAKE);
    T_CHECK(!xfer_expired(&x, 0xFFFFF000u + 5000 + XFER_IDLE_MS - 1));   /* across the wrap */
    T_CHECK(xfer_expired(&x, 0xFFFFF000u + 5000 + XFER_IDLE_MS));
    xfer_t idle; xfer_init(&idle);
    T_CHECK(!xfer_expired(&idle, 123456));
    T_EQ_INT(xfer_check(&idle), PR_XFER_UNKNOWN);
}

static void test_empty_file(void) {
    xfer_t x; xfer_begin(&x, 1, 0, 0, 0);
    T_EQ_INT(x.state, XS_COMPLETE); T_EQ_INT(xfer_check(&x), PR_OK); T_EQ_INT(xfer_percent(&x), 100);
    xfer_begin(&x, 1, 0, 1, 0); T_EQ_INT(xfer_check(&x), PR_CRC_MISMATCH);
}

/* Review M2: duplicates and gaps are not progress: a sender repeating them cannot hold the transfer (and the
 * machine's disk) past the idle limit; new bytes do. */
static void test_xfer_no_progress_expires(void) {
    xfer_t x; uint8_t d[100] = { 0 }; uint32_t to, tn;
    xfer_begin(&x, 1, 1000, 0, 0);
    T_EQ_INT(xfer_chunk(&x, 0, d, 100, 100, &to, &tn), XC_TAKE);
    for (uint32_t t = 1000; t < XFER_IDLE_MS + 100; t += 1000) {
        T_EQ_INT(xfer_chunk(&x, 0, d, 50, t, &to, &tn), XC_DUP);
        T_EQ_INT(xfer_chunk(&x, 500, d, 50, t, &to, &tn), XC_GAP);
    }
    T_CHECK(xfer_expired(&x, XFER_IDLE_MS + 100));
    xfer_begin(&x, 2, 1000, 0, 0);
    for (uint32_t t = 0, off = 0; off < 900; t += 3000, off += 100) T_EQ_INT(xfer_chunk(&x, off, d, 100, t, &to, &tn), XC_TAKE);
    T_CHECK(!xfer_expired(&x, 24000 + XFER_IDLE_MS - 1));
}

int main(void) {
    T_RUN(test_xfer_no_progress_expires);
    T_RUN(test_in_order); T_RUN(test_dup_gap_overlap); T_RUN(test_crc_mismatch); T_RUN(test_idle_timeout);
    T_RUN(test_empty_file);
    T_DONE();
}
