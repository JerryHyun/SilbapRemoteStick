#pragma once
/* Command handlers of the app protocol (docs/app-link/design.md 5.3), the same for every transport. Pure core: the
 * card is reached only through pc_store_t (fsops on the device, a temp folder in test/host/test_proto_cmd.c).
 * One request frame in, one response frame out. Implemented so far: HELLO, INFO, LIST, STAT, DELETE, SEND_BEGIN,
 * SEND_STATUS, SEND_COMMIT, SEND_ABORT, SEND_CHUNK (0x25, byte-stream transports). The rest answer UNSUPPORTED. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "listing.h"
#include "proto_frame.h"
#include "xfer.h"

enum {
    PC_HELLO = 0x01, PC_INFO = 0x02, PC_LIST = 0x10, PC_STAT = 0x11, PC_DELETE = 0x12,
    PC_SEND_BEGIN = 0x20, PC_SEND_STATUS = 0x21, PC_SEND_COMMIT = 0x22, PC_SEND_ABORT = 0x23, PC_SEND_CHUNK = 0x25,
};
#define PC_CAPS        0x00000001u  /* bit0: send/list/stat/delete as in protocol version 1 */
#define PC_MAX_CHUNK   4096u        /* SEND_CHUNK data per frame on byte-stream transports */
#define PC_WINDOW      8192u
#define PC_DELETE_MAX  32

typedef struct pc_upload pc_upload_t;   /* the store's open upload (fsops: fs_upload_t) */

typedef struct {
    void *ctx;
    /* Folder listing: open the folder (PR_OK / PR_NOT_FOUND / PR_BAD_PATH), iterate visible entries, close. */
    proto_result_t (*dir_open)(void *ctx, const char *path);
    ls_next_fn dir_next;
    void (*dir_close)(void *ctx);
    proto_result_t (*stat)(void *ctx, const char *path, uint32_t *size, uint32_t *fat_time, bool *is_dir);
    /* Batch: claim once, remove each path, release once (one detach for the batch, design.md 5.8 item 7). */
    proto_result_t (*claim)(void *ctx);
    void (*release)(void *ctx);
    proto_result_t (*remove)(void *ctx, const char *path);
    /* Upload: begin takes the disk (gate + detach) and checks space; commit renames and gives the disk back; abort
     * deletes the temp file and gives the disk back. stored: the path the file ended up under. */
    proto_result_t (*up_begin)(void *ctx, const char *path, uint32_t size, uint8_t on_conflict, pc_upload_t **u);
    proto_result_t (*up_write)(void *ctx, pc_upload_t *u, const uint8_t *data, uint32_t n);
    proto_result_t (*up_commit)(void *ctx, pc_upload_t *u, char *stored, size_t stored_sz);
    void (*up_abort)(void *ctx, pc_upload_t *u);
    uint32_t (*generation)(void *ctx);
    void (*space)(void *ctx, uint64_t *total, uint64_t *free_bytes);
    uint8_t card_state;               /* 5.6: 0 none, 1 OK, 7 broken */
    const char *fw_version, *stick_id, *name;
    uint8_t colour;
} pc_store_t;

/* Per link (connection) state. One transfer per link; the disk claim of an open transfer belongs to the link. */
typedef struct {
    bool authed;                      /* bonded/authenticated link (5.3 Auth column) */
    uint16_t mtu_payload;             /* bytes per data write; 0 for byte-stream transports */
    xfer_t x;
    pc_upload_t *u;
    uint8_t next_id;
    char path[PF_PATH_MAX + 1];
} pc_link_t;

void pc_link_init(pc_link_t *l, bool authed, uint16_t mtu_payload);
/* Handles one request frame (req, n bytes) and writes one response frame to out (cap bytes, at least
 * PF_HDR + PF_MAX_BODY). Returns the response size (always > 0 unless cap is too small). */
size_t pc_handle(const pc_store_t *s, pc_link_t *l, const uint8_t *req, size_t n, uint32_t now, uint8_t *out,
                 size_t cap);
/* A data write on a transport with a separate data channel (BLE): xfer id (u8) + offset (u32) + bytes. Returns true
 * when the caller should send SEND_ACK (pc_ack_body). A bad write aborts the transfer. */
bool pc_data(const pc_store_t *s, pc_link_t *l, const uint8_t *data, size_t n, uint32_t now);
/* Periodic: ends a transfer that has had no data for XFER_IDLE_MS (temp deleted, disk given back). Call also when
 * the link ends (pc_link_end). Returns true when it aborted something. */
bool pc_tick(const pc_store_t *s, pc_link_t *l, uint32_t now);
void pc_link_end(const pc_store_t *s, pc_link_t *l);
