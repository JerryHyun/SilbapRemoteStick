#pragma once
/* The send state machine (docs/app-link/design.md 7.3), pure bookkeeping: which bytes arrived, when to ack, when the
 * transfer is dead, whether the whole file matches. The caller does the card I/O (fsops upload) and the disk claim:
 * it writes exactly the bytes xfer_chunk() accepts, in order, and acts on the result codes. One implementation for
 * the web upload and every app transport. Host-tested in test/host/test_xfer.c. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "proto_frame.h"

#define XFER_IDLE_MS    10000u      /* no new bytes for this long: the transfer is aborted and the disk goes back */
#define XFER_ACK_EVERY  4096u       /* SEND_ACK after this many new contiguous bytes */

typedef enum { XS_IDLE, XS_RECEIVING, XS_COMPLETE } xfer_state_t;

typedef enum {
    XC_TAKE,        /* write these bytes now (they extend the contiguous prefix) */
    XC_DUP,         /* already have them: drop, no error */
    XC_GAP,         /* starts past the contiguous offset: drop, ack the offset so the sender resends from it */
    XC_TOO_LONG,    /* runs past the announced size: protocol error, abort */
    XC_NOT_RECEIVING,
} xfer_chunk_t;

typedef struct {
    xfer_state_t state;
    uint8_t id;
    uint32_t size, crc_want, crc_have, have, acked;
    uint32_t last_ms;
} xfer_t;

void xfer_init(xfer_t *x);
/* Starts a transfer (state RECEIVING, nothing received). id: the caller's xfer id. */
void xfer_begin(xfer_t *x, uint8_t id, uint32_t size, uint32_t crc32, uint32_t now);
/* A chunk at offset with n bytes. For XC_TAKE, *take_off and *take_n give the part to write (a chunk that overlaps the
 * prefix is trimmed to its new bytes); data is the chunk start, the CRC is advanced over the taken part. */
xfer_chunk_t xfer_chunk(xfer_t *x, uint32_t offset, const uint8_t *data, uint32_t n, uint32_t now,
                        uint32_t *take_off, uint32_t *take_n);
/* True once per XFER_ACK_EVERY new bytes, at completion, and after a gap: the caller sends SEND_ACK(have). */
bool xfer_ack_due(xfer_t *x, bool gap);
/* PR_OK when every byte is in and the CRC matches; PR_XFER_INCOMPLETE; PR_CRC_MISMATCH; PR_XFER_UNKNOWN. */
proto_result_t xfer_check(const xfer_t *x);
/* True when the transfer is live and has had no chunk for XFER_IDLE_MS (wrap-safe). */
bool xfer_expired(const xfer_t *x, uint32_t now);
/* Percent received, 0..100 (for the LCD). */
uint8_t xfer_percent(const xfer_t *x);
