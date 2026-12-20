#!/bin/sh
# Final sheets from the firmware renderer (main/lcd_render.c via lcd_preview --final), each picture under its
# approved r2 drawing: screens_final.sh <build-host dir> <r2 ppm dir> <outdir>
set -eu
here=$(cd "$(dirname "$0")" && pwd)
bin=${1:?usage: screens_final.sh <build-host dir> <r2 ppm dir> <outdir>}
r2=${2:?r2 ppm dir}
out=${3:?outdir}
mkdir -p "$out/ppm-final"
rm -f "$out"/ppm-final/*.ppm
"$bin/lcd_preview" --final "$out/ppm-final"
python3 "$here/screens_sheet_final.py" "$out/ppm-final" "$r2" "$out"
