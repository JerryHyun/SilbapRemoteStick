/*
 * font_lookup.c - codepoint -> glyph rows and ink boxes.  See font_lookup.h.
 */
#include "font_lookup.h"

#include <stddef.h>

#include "lcd.h"

#define GLYPH_ROWS 16u

/* Linear walk: the table has a handful of ranges, in ascending order.  NULL when cp is outside every range. */
static const uint16_t *range_rows(uint32_t cp) {
    for (unsigned i = 0; i < font_range_count; i++) {
        const font_range_t *r = &font_ranges[i];
        if (cp >= r->first && cp <= r->last) {
            return &font_glyphs[(r->offset + (cp - r->first)) * GLYPH_ROWS];
        }
    }
    return NULL;
}

const uint16_t *font_rows(uint32_t cp) {
    const uint16_t *rows = range_rows(cp);
    if (rows) return rows;
    rows = range_rows('?');
    return rows ? rows : font_glyphs;   /* the generator asserts '?' exists; never NULL even for a broken table */
}

int font_has(uint32_t cp) { return range_rows(cp) != NULL; }

int font_ink(uint32_t cp, int *x0, int *x1, int *y0, int *y1) {
    const uint16_t *rows = font_rows(cp);
    int cx0 = 16, cx1 = -1, ry0 = 16, ry1 = -1;
    for (int r = 0; r < 16; r++) {
        if (!rows[r]) continue;
        if (r < ry0) ry0 = r;
        ry1 = r;
        for (int c = 0; c < 16; c++) {
            if (rows[r] & (uint16_t)(0x8000u >> c)) {
                if (c < cx0) cx0 = c;
                if (c > cx1) cx1 = c;
            }
        }
    }
    if (cx1 < 0) return 0;
    if (x0) *x0 = cx0;
    if (x1) *x1 = cx1;
    if (y0) *y0 = ry0;
    if (y1) *y1 = ry1;
    return 1;
}
