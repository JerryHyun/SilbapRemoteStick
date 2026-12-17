#include "xfer.h"
#include <string.h>

void xfer_init(xfer_t *x) { memset(x, 0, sizeof *x); }

void xfer_begin(xfer_t *x, uint8_t id, uint32_t size, uint32_t crc32, uint32_t now) {
    xfer_init(x);
    x->state = size ? XS_RECEIVING : XS_COMPLETE;   /* an empty file is complete at once */
    x->id = id;
    x->size = size;
    x->crc_want = crc32;
    x->last_ms = now;
}

xfer_chunk_t xfer_chunk(xfer_t *x, uint32_t offset, const uint8_t *data, uint32_t n, uint32_t now,
                        uint32_t *take_off, uint32_t *take_n) {
    if (x->state != XS_RECEIVING) return XC_NOT_RECEIVING;
    if (n > x->size || offset > x->size - n) return XC_TOO_LONG;
    /* Only progress keeps the transfer alive: a sender stuck resending a stale or future offset must not keep the
     * machine's disk away forever (review M2). */
    if (offset > x->have) return XC_GAP;
    uint32_t end = offset + n;
    if (end <= x->have) return XC_DUP;
    uint32_t skip = x->have - offset;               /* overlap with what is already in */
    *take_off = x->have;
    *take_n = end - x->have;
    x->last_ms = now;
    x->crc_have = pf_crc32(x->crc_have, data + skip, *take_n);
    x->have = end;
    if (x->have == x->size) x->state = XS_COMPLETE;
    return XC_TAKE;
}

bool xfer_ack_due(xfer_t *x, bool gap) {
    if (x->state == XS_IDLE) return false;
    if (gap || x->have - x->acked >= XFER_ACK_EVERY || (x->have == x->size && x->acked != x->have)) {
        x->acked = x->have;
        return true;
    }
    return false;
}

proto_result_t xfer_check(const xfer_t *x) {
    if (x->state == XS_IDLE) return PR_XFER_UNKNOWN;
    if (x->state != XS_COMPLETE) return PR_XFER_INCOMPLETE;
    return x->crc_have == x->crc_want ? PR_OK : PR_CRC_MISMATCH;
}

bool xfer_expired(const xfer_t *x, uint32_t now) {
    return x->state != XS_IDLE && (uint32_t)(now - x->last_ms) >= XFER_IDLE_MS;
}

uint8_t xfer_percent(const xfer_t *x) {
    if (x->state == XS_IDLE) return 0;
    if (!x->size) return 100;
    return (uint8_t)((uint64_t)x->have * 100u / x->size);
}
