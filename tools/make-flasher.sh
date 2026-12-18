#!/usr/bin/env bash
# Builds flasher/firmware/<version>/ and flasher/manifest.json from an ESP-IDF build directory.
#   tools/make-flasher.sh [BUILD_DIR] [VERSION]
# BUILD_DIR defaults to ./build, VERSION to the short git commit of HEAD.
# The three parts and their offsets are read from the build's flash_args, so a layout change
# cannot silently drift from the manifest. Run it again for a new build; older version folders stay.
set -euo pipefail
cd "$(dirname "$0")/.."
BUILD=${1:-build}
VERSION=${2:-$(git rev-parse --short HEAD)}
[[ "$VERSION" =~ ^[A-Za-z0-9._-]+$ ]] || { echo "bad version: $VERSION" >&2; exit 1; }
[ -f "$BUILD/flash_args" ] || { echo "no $BUILD/flash_args (build first)" >&2; exit 1; }
if [ -f "$BUILD/flasher_args.json" ]; then :; fi

OUT=flasher/firmware/$VERSION
mkdir -p "$OUT"
parts=""
sep=""
# flash_args: first line = options, then "<offset> <path relative to BUILD>" lines.
while read -r off path; do
  [[ "$off" =~ ^0x[0-9a-fA-F]+$ ]] || continue
  name=$(basename "$path")
  cp "$BUILD/$path" "$OUT/$name"
  parts+="$sep        { \"path\": \"firmware/$VERSION/$name\", \"offset\": $((off)) }"
  sep=$',\n'
done < <(tail -n +2 "$BUILD/flash_args" | sort)
[ -n "$parts" ] || { echo "no parts found in flash_args" >&2; exit 1; }
# Sanity: the options line must match what the bootloader header already carries (the build writes
# dio / 80m / 16MB into it), because ESP Web Tools does not patch the header the way esptool does.
head -n1 "$BUILD/flash_args" > "$OUT/flash_args.txt"
grep -q -- "--flash_mode dio --flash_freq 80m --flash_size 16MB" "$OUT/flash_args.txt" \
  || { echo "flash options changed: check the bootloader header, then update this script" >&2; exit 1; }

# Offsets are JSON numbers (decimal), as the ESP Web Tools manifest schema wants.
cat > flasher/manifest.json <<JSON
{
  "name": "HoopLoop Stick",
  "version": "$VERSION",
  "new_install_prompt_erase": true,
  "new_install_improv_wait_time": 0,
  "builds": [
    {
      "chipFamily": "ESP32-S3",
      "parts": [
$parts
      ]
    }
  ]
}
JSON
printf '%s\n' "$VERSION" > flasher/firmware/LATEST
(cd "$OUT" && sha256sum *.bin > SHA256SUMS)
echo "flasher/manifest.json -> $VERSION"; ls -l "$OUT"
