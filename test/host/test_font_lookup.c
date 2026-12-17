#include "t.h"
#include "font_lookup.h"
#include "lcd.h"
#include <string.h>

/* The table holds exactly what the scenes draw: digits, ':', '?', capitals; the space is blank. */
static void test_lookup(void) {
    T_CHECK(font_has('0') && font_has('9') && font_has(':') && font_has('?') && font_has('A') && font_has('Z'));
    T_CHECK(font_has(' '));
    T_CHECK(!font_has('a'));                     /* no lowercase: the ID alphabet is capitals and digits */
    T_CHECK(!font_has(0xAC00));                  /* no Hangul: the LCD has no words */
    T_CHECK(!font_has('%'));
    T_CHECK(font_rows('A') != font_rows('B'));
    T_CHECK(font_rows(0xAC00) == font_rows('?'));   /* anything else reads as '?' */
    T_CHECK(font_rows(0x10FFFF) == font_rows('?'));
}

/* Every symbol of the stick ID alphabet has ink, and two symbols never share a bitmap. */
static void test_id_alphabet(void) {
    static const char alpha[] = "23456789ABCDEFGHJKMNPQRTUVWXYZ";
    for (const char *a = alpha; *a; a++) {
        T_CHECK(font_has((unsigned char)*a));
        T_CHECK(font_ink((unsigned char)*a, NULL, NULL, NULL, NULL));
        for (const char *b = a + 1; *b; b++) {
            T_CHECK(memcmp(font_rows((unsigned char)*a), font_rows((unsigned char)*b), 32) != 0);
        }
    }
    for (char d = '0'; d <= '9'; d++) T_CHECK(font_ink((unsigned char)d, NULL, NULL, NULL, NULL));
}

static void test_ink(void) {
    int x0 = -1, x1 = -1, y0 = -1, y1 = -1;
    T_CHECK(!font_ink(' ', &x0, &x1, &y0, &y1));
    T_EQ_INT(x0, -1);                            /* untouched for a blank glyph */
    T_CHECK(font_ink('0', &x0, &x1, &y0, &y1));
    T_CHECK(x0 >= 0 && x1 <= 7 && x1 > x0);      /* half-width: the right half of the cell stays empty */
    T_CHECK(y1 - y0 >= 8);                       /* capitals and digits are 10 rows tall */
    int w = 0;
    T_CHECK(font_ink(':', &x0, &x1, NULL, NULL)); w = x1 - x0 + 1;
    T_CHECK(w <= 3);                             /* the colon is narrow */
}

/* The whole table is a few kilobytes: the Unifont Hangul block was 366 KB for one string. */
static void test_size(void) {
    unsigned glyphs = 0;
    for (unsigned i = 0; i < font_range_count; i++) glyphs += font_ranges[i].last - font_ranges[i].first + 1;
    T_CHECK(glyphs <= 64);
}

int main(void) {
    T_RUN(test_lookup);
    T_RUN(test_id_alphabet);
    T_RUN(test_ink);
    T_RUN(test_size);
    T_DONE();
}
