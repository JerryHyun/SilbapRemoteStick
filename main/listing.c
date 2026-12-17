#include "listing.h"
#include <string.h>

/* The cursor is generation (u32) + index of the next entry (u32), little-endian. Opaque to the app. */
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

static size_t entry_size(const ls_entry_t *e) { return 1 + strlen(e->name) + 4 + 1 + 4; }

proto_result_t ls_page(uint32_t generation, const uint8_t cursor[LS_CURSOR_LEN], ls_next_fn next, void *ctx,
                       pf_wr_t *w) {
    static const uint8_t zero[LS_CURSOR_LEN];
    bool start = !cursor || !memcmp(cursor, zero, LS_CURSOR_LEN);
    uint32_t from = 0;
    if (!start) {
        if (rd32(cursor) != generation) return PR_BAD_CURSOR;
        from = rd32(cursor + 4);
        if (from == 0) return PR_BAD_CURSOR;      /* a real cursor never points at the first entry */
    }
    /* Header first, with placeholders patched once the page is known. */
    size_t at0 = w->at;
    if (!pf_put_u32(w, generation) || !pf_put_u32(w, 0)) return PR_INTERNAL;
    size_t cur_at = w->at;
    if (!pf_put_u32(w, 0) || !pf_put_u32(w, 0) || !pf_put_u8(w, 0)) return PR_INTERNAL;
    size_t count_at = w->at - 1;

    uint32_t idx = 0, total = 0, next_idx = 0;
    uint8_t count = 0;
    bool full = false;
    ls_entry_t e;
    while (next(ctx, &e)) {
        total++;
        if (idx++ < from || full) continue;
        if (count == LS_PAGE_MAX || strlen(e.name) > 255 || entry_size(&e) > w->cap - w->at) {
            if (count == 0 && !full) { w->at = at0; return PR_INTERNAL; }   /* one entry must always fit */
            full = true;
            next_idx = idx - 1;
            continue;
        }
        pf_put_str(w, e.name);
        pf_put_u32(w, e.size);
        pf_put_u8(w, e.kind);
        pf_put_u32(w, e.fat_time);
        count++;
    }
    if (from && from >= total) { w->at = at0; return PR_BAD_CURSOR; }   /* the folder shrank under the cursor */
    wr32(w->p + at0 + 4, total);
    if (full) { wr32(w->p + cur_at, generation); wr32(w->p + cur_at + 4, next_idx); }
    w->p[count_at] = count;
    return w->bad ? PR_INTERNAL : PR_OK;
}
