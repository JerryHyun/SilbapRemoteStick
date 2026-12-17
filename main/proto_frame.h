#pragma once
/* The app protocol's frame and body codec (docs/app-link/design.md 5.1-5.2). Pure: no I/O, no allocation; every
 * transport (web test route, BLE, USB CDC, TCP) moves the same bytes. Host-tested in test/host/test_proto_frame.c. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PROTO_VERSION    2          /* 2: receipt names, no FAT times, per-item reasons (protocol.md 9) */
#define PF_HDR           8          /* ver, op, seq(2), status, flags, len(2) */
#define PF_MAX_BODY      1024       /* control frames; file data travels elsewhere (5.5) */
#define PF_OP_RESPONSE   0x80
#define PF_OP_NOTIFY     0x7F
#define PF_FLAG_MORE     0x01
#define PF_PATH_MAX      64

/* Result codes (5.4). */
typedef enum {
    PR_OK = 0, PR_BAD_FRAME = 1, PR_UNSUPPORTED = 2, PR_VERSION = 3, PR_NOT_PAIRED = 4, PR_PAIRING_CLOSED = 5,
    /* 6 was LOCKED_OUT in version 1; there is no pairing lockout (owner, 2026-12-17) and the code is never sent */
    PR_WRONG_LINK = 7,              /* refused on this transport: key and network setup only over BLE or USB */
    PR_BUSY_MACHINE = 10, PR_BUSY_OTHER_DEVICE = 11, PR_BUSY_STICK = 12,
    PR_NO_CARD = 20, PR_CARD_NEEDS_PREP = 21, PR_CARD_ERROR = 22, PR_NO_SPACE = 23,
    PR_BAD_PATH = 30, PR_NOT_FOUND = 31, PR_EXISTS = 32, PR_BAD_CURSOR = 33, PR_READ_ONLY = 34,
    PR_IN_USE = 35,                 /* the folder of a send in progress (or one above it): not moved or deleted */
    PR_XFER_UNKNOWN = 40, PR_XFER_INCOMPLETE = 41, PR_CRC_MISMATCH = 42,
    PR_INTERNAL = 50,
} proto_result_t;

typedef struct {
    uint8_t ver, op, status, flags;
    uint16_t seq, len;
    const uint8_t *body;            /* points into the decoded buffer; len bytes */
} pf_frame_t;

/* Decodes one frame from buf[0..n). Returns PR_OK and fills f; PR_BAD_FRAME when the header is short, len exceeds
 * PF_MAX_BODY or the bytes present, or unknown flag bits are set; PR_VERSION when ver != PROTO_VERSION (f is still
 * filled so the caller can answer with the right seq). *used = PF_HDR + len on success (a stream may hold more). */
proto_result_t pf_decode(const uint8_t *buf, size_t n, pf_frame_t *f, size_t *used);
/* Writes the header for a body of len bytes at out (the body follows at out + PF_HDR). Returns the frame size, or
 * 0 when len > PF_MAX_BODY or cap is too small. */
size_t pf_encode_hdr(uint8_t *out, size_t cap, uint8_t op, uint16_t seq, uint8_t status, uint8_t flags, uint16_t len);

/* Joins a byte stream cut into writes (BLE command characteristic, USB CDC) into frames by the header's len. Each
 * complete frame goes to fn; a header whose len exceeds PF_MAX_BODY goes to fn as the bare header (answer BAD_FRAME)
 * and is dropped. Bytes after a frame start the next one. A write that is exactly one whole valid request while a
 * partial one waits drops the partial (resync after a broken write). */
typedef struct { uint8_t buf[PF_HDR + PF_MAX_BODY]; size_t have; } pf_join_t;
void pf_join_init(pf_join_t *j);
void pf_join_feed(pf_join_t *j, const uint8_t *p, size_t n, void (*fn)(void *ctx, const uint8_t *f, size_t n),
                  void *ctx);

/* Body reader: every get fails (returns false, sets r->bad) past the end; once bad, all later gets fail. */
typedef struct { const uint8_t *p; size_t n, at; bool bad; } pf_rd_t;
void pf_rd_init(pf_rd_t *r, const uint8_t *p, size_t n);
bool pf_get_u8(pf_rd_t *r, uint8_t *v);
bool pf_get_u16(pf_rd_t *r, uint16_t *v);
bool pf_get_u32(pf_rd_t *r, uint32_t *v);
bool pf_get_u64(pf_rd_t *r, uint64_t *v);
/* u8 length + UTF-8 bytes; copied NUL-terminated into out (cap includes the NUL). False when it does not fit or
 * contains a NUL byte. */
bool pf_get_str(pf_rd_t *r, char *out, size_t cap);
bool pf_rd_done(const pf_rd_t *r);   /* !bad and every byte consumed */
bool pf_rd_ok(const pf_rd_t *r);     /* !bad: every field asked for was there; bytes after them are ignored (requests) */

/* Body writer: same rules. */
typedef struct { uint8_t *p; size_t cap, at; bool bad; } pf_wr_t;
void pf_wr_init(pf_wr_t *w, uint8_t *p, size_t cap);
bool pf_put_u8(pf_wr_t *w, uint8_t v);
bool pf_put_u16(pf_wr_t *w, uint16_t v);
bool pf_put_u32(pf_wr_t *w, uint32_t v);
bool pf_put_u64(pf_wr_t *w, uint64_t v);
bool pf_put_str(pf_wr_t *w, const char *s);   /* fails for strings longer than 255 bytes */

/* Path rule of 5.1: relative, '/'-separated, 1..PF_PATH_MAX bytes ("" allowed only when allow_root), no empty,
 * "." or ".." segment, no segment starting with '.', no leading or trailing '/', no backslash or control byte. */
bool pf_path_ok(const char *path, bool allow_root);

/* CRC-32 as zlib's crc32() (reflected 0xEDB88320, init and final xor 0xFFFFFFFF). Chain: crc = pf_crc32(crc, ...)
 * starting from 0. */
uint32_t pf_crc32(uint32_t crc, const void *data, size_t n);
