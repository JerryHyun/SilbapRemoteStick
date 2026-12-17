#include <stdio.h>
#include <string.h>
#include "t.h"
#include "listing.h"

/* A fake folder: n entries named f00.jef, f01.jef, ... (or long names), iterated in order. */
typedef struct { int n, i, longnames; char buf[300]; } dir_t;
static bool next(void *ctx, ls_entry_t *e) {
    dir_t *d = ctx;
    if (d->i >= d->n) return false;
    if (d->longnames) { memset(d->buf, 'x', 200); snprintf(d->buf + 200, 20, "%03d", d->i); }
    else snprintf(d->buf, sizeof d->buf, "f%02d.jef", d->i);
    e->name = d->buf; e->size = (uint32_t)d->i * 10; e->kind = d->i % 5 == 0; e->fat_time = 0x5A210000u + (uint32_t)d->i;
    d->i++;
    return true;
}

typedef struct { uint32_t gen, total; uint8_t cursor[8]; uint8_t count; char first[260], last[260]; } page_t;
static proto_result_t page(dir_t *d, uint32_t gen, const uint8_t *cur, size_t cap, page_t *p) {
    static uint8_t body[PF_MAX_BODY];
    d->i = 0;
    pf_wr_t w; pf_wr_init(&w, body, cap);
    proto_result_t r = ls_page(gen, cur, next, d, &w);
    if (r != PR_OK) return r;
    pf_rd_t rd; pf_rd_init(&rd, body, w.at);
    pf_get_u32(&rd, &p->gen); pf_get_u32(&rd, &p->total);
    for (int i = 0; i < 8; i++) pf_get_u8(&rd, &p->cursor[i]);
    pf_get_u8(&rd, &p->count);
    p->first[0] = p->last[0] = 0;
    for (int i = 0; i < p->count; i++) {
        char nm[260]; uint32_t sz, t; uint8_t k;
        T_CHECK(pf_get_str(&rd, nm, sizeof nm)); pf_get_u32(&rd, &sz); pf_get_u8(&rd, &k); pf_get_u32(&rd, &t);
        if (i == 0) strcpy(p->first, nm);
        strcpy(p->last, nm);
    }
    T_CHECK(pf_rd_done(&rd));
    return r;
}
static bool is_end(const uint8_t *c) { static const uint8_t z[8]; return !memcmp(c, z, 8); }

static void test_paging(void) {
    dir_t d = { .n = 40 };
    page_t p;
    T_EQ_INT(page(&d, 7, NULL, PF_MAX_BODY, &p), PR_OK);
    T_EQ_INT(p.gen, 7); T_EQ_INT(p.total, 40); T_EQ_INT(p.count, 16);
    T_EQ_STR(p.first, "f00.jef"); T_EQ_STR(p.last, "f15.jef"); T_CHECK(!is_end(p.cursor));
    uint8_t c[8]; memcpy(c, p.cursor, 8);
    T_EQ_INT(page(&d, 7, c, PF_MAX_BODY, &p), PR_OK);
    T_EQ_STR(p.first, "f16.jef"); T_EQ_STR(p.last, "f31.jef");
    memcpy(c, p.cursor, 8);
    T_EQ_INT(page(&d, 7, c, PF_MAX_BODY, &p), PR_OK);
    T_EQ_INT(p.count, 8); T_EQ_STR(p.last, "f39.jef"); T_CHECK(is_end(p.cursor));
}

/* A cursor from before a change (generation moved) or past a shrunken folder restarts the list. */
static void test_stale_cursor(void) {
    dir_t d = { .n = 40 };
    page_t p;
    page(&d, 7, NULL, PF_MAX_BODY, &p);
    uint8_t c[8]; memcpy(c, p.cursor, 8);
    T_EQ_INT(page(&d, 8, c, PF_MAX_BODY, &p), PR_BAD_CURSOR);
    d.n = 10;
    T_EQ_INT(page(&d, 7, c, PF_MAX_BODY, &p), PR_BAD_CURSOR);
    uint8_t forged[8] = { 7, 0, 0, 0, 0, 0, 0, 0 };                   /* index 0 with a generation: never issued */
    T_EQ_INT(page(&d, 7, forged, PF_MAX_BODY, &p), PR_BAD_CURSOR);
}

/* Long names: a page stops when the body is full, never splits an entry, and the next page continues there. */
static void test_body_limit(void) {
    dir_t d = { .n = 20, .longnames = 1 };
    page_t p; int seen = 0; uint8_t c[8] = { 0 };
    for (int guard = 0; guard < 20; guard++) {
        T_EQ_INT(page(&d, 1, seen ? c : NULL, PF_MAX_BODY, &p), PR_OK);
        T_CHECK(p.count >= 1 && p.count <= 4);                          /* 213-byte entries, 1024-byte body */
        seen += p.count;
        if (is_end(p.cursor)) break;
        memcpy(c, p.cursor, 8);
    }
    T_EQ_INT(seen, 20);
    T_EQ_INT(page(&d, 1, NULL, 30, &p), PR_INTERNAL);                  /* not even one entry fits */
}

static void test_empty(void) {
    dir_t d = { .n = 0 };
    page_t p;
    T_EQ_INT(page(&d, 3, NULL, PF_MAX_BODY, &p), PR_OK);
    T_EQ_INT(p.total, 0); T_EQ_INT(p.count, 0); T_CHECK(is_end(p.cursor));
}

int main(void) {
    T_RUN(test_paging); T_RUN(test_stale_cursor); T_RUN(test_body_limit); T_RUN(test_empty);
    T_DONE();
}
