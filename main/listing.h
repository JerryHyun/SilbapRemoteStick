#pragma once
/* LIST (docs/app-link/design.md 5.3): one page of a folder, with an opaque 8-byte cursor tied to the disk
 * generation. Pure: the caller supplies the folder's entries in directory order through an iterator that already
 * skips what the app must not see (fs_hidden_name, dot names). Host-tested in test/host/test_listing.c. */
#include <stdbool.h>
#include <stdint.h>
#include "proto_frame.h"

#define LS_PAGE_MAX   16
#define LS_CURSOR_LEN 8

typedef struct {
    const char *name;       /* valid until the next call of the iterator */
    uint32_t size;
    uint8_t kind;           /* 0 file, 1 folder */
    uint32_t fat_time;      /* FAT date << 16 | time, 0 = unknown */
} ls_entry_t;

/* Fills e with the next entry and returns true, or returns false at the end. Restarted by ls_rewind. */
typedef bool (*ls_next_fn)(void *ctx, ls_entry_t *e);

/* Writes the LIST response body for the page that starts at cursor (all-zero = start) into w:
 * generation (u32), total entries (u32), next cursor (8 bytes, zero = end), count (u8), entries.
 * A page holds up to LS_PAGE_MAX entries and fewer when the body would exceed w's room (the next cursor then
 * points at the first entry left out), so a response is always one frame. Returns PR_BAD_CURSOR when the cursor
 * came from another generation or points past the end (the app restarts at the top), PR_INTERNAL when not even one
 * entry fits. */
proto_result_t ls_page(uint32_t generation, const uint8_t cursor[LS_CURSOR_LEN], ls_next_fn next, void *ctx,
                       pf_wr_t *w);
