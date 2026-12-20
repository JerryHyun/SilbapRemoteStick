#!/bin/sh
# Builds lcd_screens with the system compiler and renders the whole screen set, today (c-) and proposed (p-):
# screens.sh <outdir> [ID] [RRGGBB]   (PPMs in <outdir>/ppm; PNGs, @4x PNGs, sheet-flow.png, sheet-pairing.png in <outdir>)
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=${1:?usage: screens.sh <outdir> [ID] [RRGGBB]}
mkdir -p "$out/ppm"
cc -std=c11 -O1 -Wall -Wextra -I"$here/../../main" -o "$out/lcd_screens" \
    "$here/lcd_screens.c" "$here/../../main/font_lookup.c" "$here/../../main/font_data.c" -lm
rm -f "$out"/ppm/*.ppm
"$out/lcd_screens" "$out/ppm" "${2:-WW8M}" "${3:-00ACC1}"
python3 "$here/screens_sheet.py" "$out/ppm" "$out"
