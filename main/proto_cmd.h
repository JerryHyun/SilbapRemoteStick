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
    PC_IDENTIFY = 0x03, PC_RENAME = 0x04, PC_OPEN_PAIRING = 0x05, PC_FORGET_ME = 0x06, PC_FORGET_ALL = 0x07,
    PC_MOVE = 0x13, PC_TEST_FILE = 0x24,
    PC_WIFI_SET = 0x30, PC_WIFI_ENABLE = 0x31, PC_APP_KEY_SET = 0x32,
    PC_CARD_STATE = 0x40, PC_CARD_PREPARE = 0x41, PC_READ_TEST = 0x42,
    PC_NOTIFY_SEND_ACK = 0x01, PC_NOTIFY_PHASE = 0x02, PC_NOTIFY_DISK_CHANGED = 0x03, PC_NOTIFY_PAIRING = 0x04,
};
#define PC_TEST_NAME   "TEST.TXT"
#define PC_TEST_TEXT   "HoopLoop Stitch: this stick works.\r\n"
#define PC_NAME_MAX    16
#define PC_CAPS        0x00000001u  /* bit0: everything in protocol.md for this PROTO_VERSION */
#define PC_MAX_CHUNK   (PF_MAX_BODY - 5u)   /* SEND_CHUNK data per frame on byte-stream transports: 1019 */
#define PC_ATT_MAX     512u                 /* an ATT attribute value is at most 512 bytes (Core Vol 3 F 3.2.9) */
#define PC_WINDOW      8192u
#define PC_DELETE_MAX  32

/* What CARD_PREPARE's EXISTS answers (protocol.md 4.5): the volume's files and folders as last counted, flags bit0 =
 * "or more" (the count stopped at its cap), bit1 = unknown contents (a volume the stick cannot mount; counts are 0). */
typedef struct { uint32_t files, dirs; uint8_t flags; } pc_exists_t;
enum { PC_EXISTS_OR_MORE = 0x01, PC_EXISTS_UNKNOWN = 0x02 };

typedef struct pc_upload pc_upload_t;   /* the store's open upload (fsops: fs_upload_t) */

/* Why the stored name differs from the requested one (receipt "reason", a bit set; 0 = stored as asked). */
enum { PC_NAME_CONFLICT = 0x01,          /* the name existed and on-conflict 2 added " (n)" */
       PC_NAME_NOT_FAT = 0x02,           /* characters FAT cannot hold were mapped, trailing dots/spaces removed */
       PC_NAME_SHORTENED = 0x04 };       /* reserved: this firmware never shortens a name */
#define PC_STORED_MAX  255               /* a stored name: up to 255 bytes (mapped characters take 3 bytes each) */
/* The receipt of a send (SEND_COMMIT, TEST_FILE): where the file is and under which name. */
typedef struct {
    char folder[PF_PATH_MAX + 1];         /* as requested ("" = root) */
    char name[PC_STORED_MAX + 1];         /* the name on the card */
    char original[PF_PATH_MAX + 1];       /* the name the app asked for */
    uint8_t reason;                       /* PC_NAME_* bits */
} pc_receipt_t;

/* Transport of a link: decides which commands it may carry (C1: keys and Wi-Fi settings never over Wi-Fi). */
typedef enum { PC_LINK_BLE = 0, PC_LINK_WIFI = 1, PC_LINK_USB = 2 } pc_link_kind_t;

typedef struct {
    void *ctx;
    /* Folder listing: open the folder (PR_OK / PR_NOT_FOUND / PR_BAD_PATH), iterate visible entries, close. */
    proto_result_t (*dir_open)(void *ctx, const char *path);
    ls_next_fn dir_next;
    void (*dir_close)(void *ctx);
    proto_result_t (*stat)(void *ctx, const char *path, uint32_t *size, bool *is_dir);
    /* Batch: claim once, remove each path, release once (one detach for the batch, design.md 5.8 item 7). */
    proto_result_t (*claim)(void *ctx);
    void (*release)(void *ctx);
    proto_result_t (*remove)(void *ctx, const char *path);
    /* Upload: begin takes the disk (gate + detach) and checks space; commit closes the temp file, reads it back from
     * the card and checks size and CRC against what the app announced (PR_CRC_MISMATCH: nothing stored), renames it
     * and gives the disk back, filling the receipt; abort deletes the temp file and gives the disk back. */
    proto_result_t (*up_begin)(void *ctx, const char *path, uint32_t size, uint8_t on_conflict, pc_upload_t **u);
    proto_result_t (*up_write)(void *ctx, pc_upload_t *u, const uint8_t *data, uint32_t n);
    proto_result_t (*up_commit)(void *ctx, pc_upload_t *u, uint32_t size, uint32_t crc, pc_receipt_t *r);
    void (*up_abort)(void *ctx, pc_upload_t *u);
    uint32_t (*generation)(void *ctx);
    void (*space)(void *ctx, uint64_t *total, uint64_t *free_bytes);
    proto_result_t (*move)(void *ctx, const char *from, const char *to_folder);
    /* Device services; NULL = the command answers UNSUPPORTED (a build or a stage without it). */
    void (*identify)(void *ctx);
    bool (*window_open)(void *ctx);                            /* pairing window: IDENTIFY unbonded */
    proto_result_t (*set_name)(void *ctx, const char *name);
    uint16_t (*open_pairing)(void *ctx);                       /* returns seconds left */
    proto_result_t (*forget_me)(void *ctx, void *peer);        /* after the response is sent */
    proto_result_t (*forget_all)(void *ctx);
    proto_result_t (*wifi_set)(void *ctx, const char *ssid, const char *pw);
    uint8_t (*wifi_enable)(void *ctx, bool on);                /* returns the Wi-Fi state */
    proto_result_t (*app_key_set)(void *ctx, void *peer, const uint8_t key[32]);
    proto_result_t (*card_info)(void *ctx, uint64_t *card_bytes, uint64_t *exposed_bytes, uint8_t *profile);
    /* erase: the person confirmed that files on the card may be erased; without it a card with files answers EXISTS and
     * fills *ex. */
    proto_result_t (*card_prepare)(void *ctx, uint8_t profile, uint32_t confirm_mib, bool erase, pc_exists_t *ex);
    uint8_t (*read_test)(void *ctx, bool start);               /* 0 running, 1 read, 2 not read in 60 s */
    uint8_t (*bond_count)(void *ctx);
    uint8_t (*wifi_state)(void *ctx);
    void (*diag)(char *out, size_t sz);   /* what failed last (diag.h): INFO's spare text while no other device sends */
    uint8_t (*wifi_reason)(void *ctx);   /* why the last join failed: 0 none/unknown, 1 wrong password, 2 network not found, 3 other */
    uint8_t card_state;               /* 5.6: the card slot (CARD_* in card_layout.h) */
    uint8_t disk_kind;                /* 0 from card_state, 2 internal flash disk (file ops go there) */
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
    void *peer;                       /* the bonded peer (forget_me, app_key_set); NULL on the USB setup channel */
    pc_link_kind_t kind;              /* USB: authed only while the pairing window is open; Wi-Fi: no key setup */
    uint8_t ended_id;                 /* the transfer a card error ended, and why: SEND_STATUS / SEND_COMMIT on */
    proto_result_t ended_err;         /* that id answer the reason (the BLE data channel has no answer frame) */
} pc_link_t;
/* One writer across all links (6.2): the link that holds an open transfer or runs a batch. A second link gets
 * BUSY_OTHER_DEVICE for writes; reads are never blocked. */
const pc_link_t *pc_writer(void);
void pc_reset(void);                  /* forget every link (boot; host tests) */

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
