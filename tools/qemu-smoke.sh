#!/usr/bin/env bash
# Boots the built firmware in Espressif's QEMU and checks the boot log (docs/app-link/emulator.md).
# Usage: tools/qemu-smoke.sh [build-dir] [timeout-seconds]
# Exit: 0 all required lines seen, 1 a line missing or a crash, 2 QEMU or the build is missing.
set -u
BUILD=${1:-build}
SECS=${2:-30}
QEMU=$(command -v qemu-system-xtensa || true)
if [ -z "$QEMU" ]; then
    echo "qemu-system-xtensa not found: python \$IDF_PATH/tools/idf_tools.py install qemu-xtensa, then . export.sh" >&2
    exit 2
fi
if [ ! -f "$BUILD/flash_args" ]; then echo "no $BUILD/flash_args: build first (idf.py build)" >&2; exit 2; fi
IMG=$BUILD/qemu-smoke-flash.bin
LOG=$BUILD/qemu-smoke.log
(cd "$BUILD" && esptool.py --chip esp32s3 merge_bin --fill-flash-size 16MB -o qemu-smoke-flash.bin @flash_args) \
    >/dev/null || { echo "merge_bin failed" >&2; exit 2; }
timeout "$SECS" "$QEMU" -nographic -machine esp32s3 -drive "file=$IMG,if=mtd,format=raw" >"$LOG" 2>&1 </dev/null
cat "$LOG"
echo "----"
rc=0
for want in "cpu_start: Pro cpu start user code" "main_task: Calling app_main()"; do
    if grep -qF "$want" "$LOG"; then echo "ok:      $want"; else echo "MISSING: $want"; rc=1; fi
done
# Expected in QEMU (no SD/MMC model): the no-card path. Reported, not required (the order of init may change).
for info in "no SD card" "USB start failed" "ready at"; do
    grep -qF "$info" "$LOG" && echo "seen:    $info"
done
if grep -qE "Guru Meditation|abort\(\) was called|Rebooting\.\.\." "$LOG"; then echo "CRASH in the log"; rc=1; fi
exit $rc
