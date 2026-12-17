# Emulator (Espressif QEMU) for the app-link firmware

Written 2026-12-17. Sources read that day: the ESP-IDF v5.5.2 guide "QEMU Emulator"
(docs.espressif.com/projects/esp-idf/en/v5.5.2/esp32s3/api-guides/tools/qemu.html) and Espressif's QEMU README and
ESP32-S3 page (github.com/espressif/esp-toolchain-docs, `qemu/README.md`, `qemu/esp32s3/README.md`).

## What Espressif's QEMU emulates for the ESP32-S3

From the "Supported features" table of `qemu/README.md`:

| Asked about | ESP32-S3 in QEMU | Notes from the docs |
|---|---|---|
| Flash (NOR SPI, MMU) | Yes | Image must be 2, 4, 8 or 16 MB and match `CONFIG_ESPTOOLPY_FLASHSIZE` (ours: 16 MB) |
| NVS | Yes, by consequence | NVS lives in flash; no separate entry |
| UART | Yes | Console; `idf.py qemu monitor` attaches IDF Monitor |
| Timers | Yes | SysTimer and Timer Groups (TG0 watchdog on at reset; RTC WDT not emulated) |
| GPIO | Strap only | "GPIO strap" yes; "GPIO matrix / IOMUX" no. The button (GPIO0) cannot be pressed; no GPIO monitor command is documented |
| eFuse | Yes | All zero by default (so the MAC, and our stick ID, are zero unless a `qemu_efuse.bin` is given) |
| SD/SPI | No | "SD/MMC" not supported on ESP32-S3; "GP SPI" not supported (the LCD is on SPI) |
| USB-OTG / TinyUSB device | No | "USB" not supported on any target |
| Wi-Fi | No | "The Ethernet controller can be used for networking instead" (OpenCores Ethernet, not real hardware) |
| BLE | No | "Bluetooth" not supported |
| Other | RNG, GDMA, AES, SHA, RSA, HMAC, DS, TWAI, PSRAM (with `-m`), RGB framebuffer (virtual) | LEDC, RMT, I2C, I2S, ULP not supported |

## What it can prove for this firmware

- The image boots: second-stage bootloader, partition table, app start, FreeRTOS, NVS init and settings load,
  clock floor, the parts of `app_main` that do not touch SD, SPI, USB or radios.
- A panic or watchdog during early boot (the backtrace is decoded by IDF Monitor).

## What it cannot prove

- Nothing about the card (no SD/MMC), the disk the machine sees (no USB device), BLE, Wi-Fi, the LCD (GP SPI) or
  the button (no GPIO input): every path the app link adds. Those are covered by host tests instead
  (`test/host/`, the scripted sessions in `test_session.c`), and by the hardware checklist.
- `sdcard_init` will fail (no SD/MMC): the firmware is expected to log "no SD card" and keep running, which is in
  itself a useful check of the no-card path.
- The factory-reset "release" wait needs GPIO0 held low after boot: not possible without a GPIO input model, so it
  stays a host test (`test_restart_gate.c`) and a hardware check.

## Status on the build machine (2026-12-17)

`python $IDF_PATH/tools/idf_tools.py install qemu-xtensa` downloaded
`qemu-xtensa-softmmu-esp_develop_9.2.2_20250817-aarch64-linux-gnu`, then refused to keep it: the binary needs
`libslirp.so.0` and the VM lacks the Ubuntu package **`libslirp0`** (the others the guide lists, `libgcrypt20`,
`libglib2.0-0t64`, `libpixman-1-0`, `libsdl2-2.0-0`, are present). Installing system packages needs sudo, which was
not allowed, so **the firmware was not booted in QEMU**. After `sudo apt-get install -y libslirp0`:

```
. ~/esp/esp-idf/export.sh
python $IDF_PATH/tools/idf_tools.py install qemu-xtensa
. ~/esp/esp-idf/export.sh
tools/qemu-smoke.sh            # boots build/ in QEMU, greps the boot log, exit 0 on success
idf.py qemu monitor            # interactive (Ctrl-] leaves IDF Monitor)
```

## The smoke script

`tools/qemu-smoke.sh [build-dir] [timeout-seconds]` (defaults `build`, 30): makes the 16 MB flash image from
`flash_args` (`esptool.py --chip esp32s3 merge_bin --fill-flash-size 16MB`), runs
`qemu-system-xtensa -nographic -machine esp32s3 -drive file=...,if=mtd,format=raw` under `timeout`, and checks
the log for, in order: the bootloader handing over (`cpu_start: Pro cpu start user code`), `app_main` running
(`main_task: Calling app_main()`), settings loaded (the `settings` tag), and the no-card path (`no SD card`). It
fails (exit 1) when a line is missing or the log shows `Guru Meditation` / `abort()`, and exits 2 when QEMU is not
installed. Boot log lines are printed for the record.
