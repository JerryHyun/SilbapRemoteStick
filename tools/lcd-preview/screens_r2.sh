#!/bin/sh
# Round-2 screen set: writes the round-2 font table (lower case + % - . /), builds lcd_screens_r2 against it and
# renders the r2 PNGs and sheets: screens_r2.sh <outdir>
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=${1:?usage: screens_r2.sh <outdir>}
mkdir -p "$out/ppm-r2"
python3 "$here/gen_font_r2.py" "$here/../../main/font_data.c" "$out/font_data_r2.c"
cc -std=c11 -O1 -Wall -Wextra -I"$here/../../main" -o "$out/lcd_screens_r2" \
    "$here/lcd_screens_r2.c" "$here/../../main/font_lookup.c" "$out/font_data_r2.c" -lm
rm -f "$out"/ppm-r2/*.ppm
"$out/lcd_screens_r2" "$out/ppm-r2"
python3 "$here/screens_sheet_r2.py" "$out/ppm-r2" "$out"
