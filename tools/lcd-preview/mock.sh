#!/bin/sh
# Builds lcd_mock with the system compiler and renders the proposals: mock.sh <outdir>
# (PPMs in <outdir>/ppm, 6x PNGs, sheet.png and sheet.html in <outdir>).
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=${1:?usage: mock.sh <outdir>}
mkdir -p "$out/ppm"
cc -std=c11 -O1 -Wall -Wextra -I"$here/../../main" -o "$out/lcd_mock" \
    "$here/lcd_mock.c" "$here/../../main/font_lookup.c" "$here/../../main/font_data.c" -lm
rm -f "$out"/ppm/*.ppm
"$out/lcd_mock" "$out/ppm"
python3 "$here/mock_sheet.py" "$out/ppm" "$out" 6
