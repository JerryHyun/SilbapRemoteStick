#!/usr/bin/env python3
"""Writes a font_data.c for the round-2 mockups: main/font_data.c plus the 26 lower-case letters and four marks
(% - . /), drawn by hand in the firmware font's own style (8x16 cell, 1 px strokes, letters in columns 1..6,
x-height rows 6..13 under the capitals' rows 4..13, descenders to row 15).  Not from any font file.

usage: gen_font_r2.py <main/font_data.c> <out.c>

Byte cost printed: 32 bytes per glyph (16 rows of uint16_t) plus 12 bytes per new font_range_t."""
import re
import sys

# rows 4..15 of each glyph (rows 0..3 are empty in every glyph of the table), high byte of the 16-bit row
LOWER = {
    "a": "00 00 3C 42 02 3E 42 42 46 3A 00 00",
    "b": "40 40 5C 62 42 42 42 42 62 5C 00 00",
    "c": "00 00 3C 42 40 40 40 40 42 3C 00 00",
    "d": "02 02 3A 46 42 42 42 42 46 3A 00 00",
    "e": "00 00 3C 42 42 7E 40 40 42 3C 00 00",
    "f": "0C 10 10 7C 10 10 10 10 10 10 00 00",
    "g": "00 00 3E 42 42 42 42 46 3A 02 42 3C",
    "h": "40 40 5C 62 42 42 42 42 42 42 00 00",
    "i": "08 00 18 08 08 08 08 08 08 3E 00 00",
    "j": "04 00 0C 04 04 04 04 04 04 04 44 38",
    "k": "40 40 42 44 48 70 48 44 42 42 00 00",
    "l": "18 08 08 08 08 08 08 08 08 3E 00 00",
    "m": "00 00 76 49 49 49 49 49 49 49 00 00",
    "n": "00 00 5C 62 42 42 42 42 42 42 00 00",
    "o": "00 00 3C 42 42 42 42 42 42 3C 00 00",
    "p": "00 00 5C 62 42 42 42 62 5C 40 40 40",
    "q": "00 00 3A 46 42 42 42 46 3A 02 02 02",
    "r": "00 00 5C 62 42 40 40 40 40 40 00 00",
    "s": "00 00 3C 42 40 30 0C 02 42 3C 00 00",
    "t": "10 10 7C 10 10 10 10 10 10 0C 00 00",
    "u": "00 00 42 42 42 42 42 42 46 3A 00 00",
    "v": "00 00 42 42 42 24 24 24 18 18 00 00",
    "w": "00 00 41 49 49 49 49 49 49 36 00 00",
    "x": "00 00 42 42 24 18 18 24 42 42 00 00",
    "y": "00 00 42 42 42 42 42 46 3A 02 42 3C",
    "z": "00 00 7E 02 04 08 10 20 40 7E 00 00",
}
MARKS = {
    "%": "22 54 54 28 08 10 14 2A 2A 44 00 00",
    "-": "00 00 00 00 00 3C 00 00 00 00 00 00",
    ".": "00 00 00 00 00 00 00 00 18 18 00 00",
    "/": "02 04 04 08 08 10 10 20 20 40 00 00",
}


def rows(spec):
    r = ["0x0000"] * 4 + ["0x%02X00" % int(b, 16) for b in spec.split()]
    assert len(r) == 16
    return ", ".join(r)


def main():
    src = open(sys.argv[1], encoding="utf-8").read()
    base = len(re.findall(r"/\* U\+[0-9A-F]{4} ", src))
    extra = [("%", MARKS["%"]), ("-", MARKS["-"]), (".", MARKS["."]), ("/", MARKS["/"])] + sorted(LOWER.items())
    lines = "".join("    /* U+%04X '%s' */ %s,\n" % (ord(ch), ch, rows(spec)) for ch, spec in extra)
    assert src.rstrip().endswith("};"), "font_glyphs[] must be the last array"
    cut = src.rstrip().rfind("};")
    src = src[:cut] + lines + "};\n"
    ranges = (
        "const font_range_t font_ranges[] = {\n"
        "    { 0x0020, 0x0020,     0 },\n"
        "    { 0x0025, 0x0025, %5d },\n"
        "    { 0x002D, 0x002F, %5d },\n"
        "    { 0x0030, 0x003A,     1 },\n"
        "    { 0x003F, 0x003F,    12 },\n"
        "    { 0x0041, 0x005A,    13 },\n"
        "    { 0x0061, 0x007A, %5d },\n"
        "};\n" % (base, base + 1, base + 4)
    )
    src = re.sub(r"const font_range_t font_ranges\[\] = \{.*?\n\};\n", ranges, src, count=1, flags=re.S)
    src = src.replace("font_last_cp = 0x005A", "font_last_cp = 0x007A")
    open(sys.argv[2], "w", encoding="utf-8").write(src)
    lc = 26 * 32 + 12
    mk = 4 * 32 + 2 * 12
    print("font r2: %d glyphs; lower case %d bytes (26 x 32 + one range 12); marks %d bytes (4 x 32 + two ranges 24)"
          % (base + len(extra), lc, mk))


if __name__ == "__main__":
    main()
