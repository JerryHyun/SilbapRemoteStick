# App link: design

Status: design for review, written 2026-12-17 on branch `app-link`; review fixes (protocol version 2) applied the
same day, see section 13. Product name: HoopLoop Remote Stick (리모트 스틱). Words: **pairing** (페어링) and
**connection code** (연결 코드, the 6-digit passkey on the LCD). Stages 1 and 2 are implemented on that branch
and build with ESP-IDF v5.5.2 (section 11 has the status table); every later stage is a plan. Nothing in this
document was run on hardware. Statements about today's code cite
`file:line` as of commit `f2e7888`; claims that need a device are collected in section 12.

## 1. What this is for

The T-Dongle-S3 sits in the embroidery machine's USB port and shows the machine an SD card as a USB stick. Today a
person puts designs on it through a web page or WebDAV over Wi-Fi. The goal is that the HoopLoop app (iPad, phone,
desktop) sends designs to it directly, sees what is on it and deletes files, with no web page, no IP address and no
setup access point.

### Goals

1. One command set (section 5) carried over Bluetooth LE now, and over the USB setup channel and Wi-Fi later, so
   the app and the firmware each have one implementation of the logic.
2. One owner of the disk at a time. A wireless write never happens while the machine is writing; the machine is
   told about every wireless change by the existing detach/re-attach (replug) path.
3. A file counts as sent only when the stick says so (stored path and byte count). The app never re-uploads on its
   own; it may ask again read-only.
4. The stick can be told apart from other sticks without setup (4-character ID and a colour), and only a paired
   device can change the disk.
5. Each stage is small, host-tested where the logic is pure, and ends with a checklist the owner can run.

### Non-goals

- Firmware update over the air. Firmware goes on by cable only (owner decision; OTA was removed in `506dcef`).
- Accounts, cloud, queues, background sync. The app talks to a stick in range, nothing else.
- Reading designs back from the stick into the app (only names, sizes and receipts travel back).
- Automatic choice of the "old machine" card format. The app never picks it for the person (the person chooses the profile, 8.1).
- Changing how the refresh/replug works. It works on the owner's Janome MC100E and is reused as is.

## 2. Decisions (binding, from the owner)

| # | Decision |
|---|---|
| D1 | DIY hardware (users buy the dongle and card). No OTA. |
| D2 | Settings live only in on-board NVS. The card holds designs only: no setup file, help file or logs on it. |
| D3 | The firmware prepares cards (no `tools/mkcard.py` for users). Default exposed disk FAT32, 4 GiB, 4 KiB clusters. "Old machine" profile FAT16, 1.9 GiB, 32 KiB clusters, a choice of the person at any time (owner 2026-12-18; the firmware accepts either profile on any card). The rest of a large card is left unused. No internal-flash disk: the variant was removed before beta (review-5 Q3: no power-cut protection). |
| D4 | Web pages, WebDAV and the setup access point go away at the end. Wi-Fi is then used only by the app, with the same commands as Bluetooth, off by default, answering only a paired device's key, local network only. BLE comes first. Until the app path is complete the existing web upload keeps working. |
| D5 | Pairing (페어링): a 6-digit connection code (연결 코드) shown on the LCD, new and random for every attempt; no lockout; a failed or cancelled attempt changes nothing; the least recently used BLE bond is evicted only after a ninth device's pairing succeeded; Just Works and legacy pairing refused (owner, 2026-12-17). Stick ID of 4 characters from a 30-symbol alphabet plus a colour derived from it, in the app (the LCD draws the ID in white on every stick since 2026-12-20; the colour index stays in the advertising data and HELLO). Up to 8 bonds (least recently used evicted), 2 connections, 1 writer; a second device gets BUSY. |
| D6 | A PC without Bluetooth is set up over the USB cable: a setup channel beside mass storage, modelled on Improv Wi-Fi serial provisioning. |
| D7 | Button (GPIO0, the only one): short press = re-present the disk (exists). 2 s = "연결 받기" for 5 minutes: BLE pairing and the USB setup channel open together (the stick re-enumerates as mass storage + setup channel for that window only, and back to mass storage only when the window closes; a stick with no bonds starts in this state. Owner, 2026-12-18: at rest the stick is mass storage and nothing else, always). 15 s shows "release to reset" and the factory reset runs when the button is RELEASED in [15 s, 20 s) (release at 20 s or later cancels; section 9). Hold-while-plugging is ROM download mode and is not ours. Every firmware-initiated restart first shows a release prompt and waits for the release. |
| D8 | Factory reset wipes Wi-Fi settings, bonds and the user-given name. It keeps the stick ID, the card's files and the card format. |
| D9 | Placement is decided by the app per format: Janome JEF goes to exactly `EMB/Embf/`, everything else to the root. The folder is pre-created. "Sent" only on the stick's receipt. No auto re-upload; a read-only "다시 확인" receipt query. A test transfer at first connection. File list (paged, 16 entries, opaque cursor, disk generation number), delete (one, or a batch of up to 32 paths with one detach/re-attach) and move between folders, for all files whoever put them there. |
| D10 | One owner of the disk: a wireless write/delete detaches from USB, writes, re-attaches, using the existing refresh/replug code. If the host wrote within the quiet window the stick refuses with BUSY and the app offers a manual retry. The host's eject (START STOP UNIT, PREVENT/ALLOW MEDIUM REMOVAL) counts as "host let go". |
| D11 | No staging area (2026-12-17). A received file is written straight to the card while the disk is detached from the machine for the whole reception (section 5.8). The partition table stays as it is unless a later stage needs a change for its own reason. |
| D13 | Owner 2026-12-18: any card can be formatted from the app, in the format the person chooses, including a card the stick cannot read and a card that holds files, with an explicit erase confirmation in CARD_PREPARE; never from the button (the button never touches the card's files; factory reset keeps files and format). The app asks twice when something would be lost (8.1). No protocol version or capability change (nothing was released). |
| D12 | The firmware never deletes the old setup files (`silbap-setup*.txt`, `silbap-help.txt`) from the card; the user does (2026-12-17). |

## 3. Today's code (read, not run)

### 3.1 Module map

| Area | Files | Role |
|---|---|---|
| Boot | `main/main.c` | NVS, LCD, settings, mount, USB, net, web, refresh, button, LCD task, in that order |
| Disk to the host | `main/usb_msc.c`, `main/usb_msc.h` | TinyUSB MSC callbacks; READ10/WRITE10 straight to the card through a partition window; stamps the last READ10/WRITE10 time; VBUS forcing for replug |
| Card | `main/sdcard.c`, `main/partition_card.c` | SDMMC init, MBR check (partition 1 type 0x0C), FatFs mount through a window, remount, volume serial, recursive `sdcard_lock` |
| Refresh/replug | `main/refresh.c`, `main/refresh_policy.c/.h` | Presence poll, coherency remount after a quiet bus, VBUS replug so the host re-reads the directory, counting, LED. **Works on the owner's machine; untouched by this design except one addition in stage 2 (section 4).** |
| Web file writes | `main/fsops.c`, `main/fsops_esp.c`, `main/api_files.c`, `main/webdav.c` | Every web/WebDAV mutation: mkdir, rename, move, delete, upload (temp file in `.hooploop/tmp`, then rename; `.silbap/tmp` before version 2) |
| Web settings | `main/api_settings.c`, `main/settings*.c`, `main/web*.c`, `main/provision.c`, `main/netif.c`, `main/dns_reply.c`, `main/ssid_list.c`, `web/` | Status, settings, password, Wi-Fi, time, help; setup AP + captive portal; SPA |
| Button | `main/button.c`, `main/button_policy.c/.h` | Poll + pure decisions: short = refresh (or rotate the picture), 2 s = pairing window, release in [15 s, 20 s) = factory reset |
| Display | `main/lcd.c`, `main/lcd_ui.c`, `main/lcd_scene.c/.h`, `main/lcd_render.c/.h`, `main/font_*` | 160x80 ST7735; pure scene model + pure renderer + the one task that owns the panel and the LED |
| Time | `main/timekeep*.c` | Clock floor in NVS (no RTC) |
| Names | `components/namemap` | Romanisation for the web list (display only) |
| Help | `components/helptext` | Built-in help for `GET /api/help` (stage 1 moved it here) |

### 3.2 Finding: what happens today when the web writes while the machine writes

Asked first: is a wireless (web/WebDAV) write refused or deferred while the host is writing? **No. It is neither
refused nor deferred. It runs at once, interleaved with the host at sector granularity only.**

- The host's WRITE10 only stamps a time and writes sectors under `sdcard_lock`
  (`main/usb_msc.c:129`, `main/usb_msc.c:140-143`). Nothing on the web side reads that stamp:
  `usb_msc_last_write_ms()` is used only in `main/refresh.c` (grep: no caller in `fsops.c`, `api_files.c`,
  `webdav.c`).
- An upload starts with `fs_upload_begin` (`main/fsops.c:283-322`): it checks the folder, free space and the temp
  file, never the USB side. Chunks are written in `flush` (`main/fsops.c:325-338`) and committed by a rename
  (`main/fsops.c:391-437`), each step under `sdcard_lock`. Called from `main/api_files.c:388-415` and
  `main/webdav.c:327-352`. Delete, mkdir, rename and move (`main/fsops.c:107-271`) are the same.
- `sdcard_lock` keeps a FatFs step and a host sector transfer from running at the same instant. It does not make
  the two views of the FAT agree. FatFs's cached FAT/directory window is refreshed only by the coherency remount,
  which runs after 3 s with no READ10, WRITE10 or web activity (`main/refresh.c:108`, `main/refresh.c:407`,
  `main/refresh.c:427-428`) and never while a web operation is in flight (`main/refresh.c:446`). So a web write
  that starts within 3 s of a machine write allocates clusters from a FAT that does not yet contain the machine's
  file; and the machine keeps its own cached FAT until the replug (`main/refresh.c:354`, `main/refresh.c:497`),
  which comes only after the web write. Either side can then overwrite the other's FAT or directory sectors:
  cross-linked or lost files. Not reproduced; it follows from the code.
- The replug that tells the machine to re-read waits for 3 s without READ10 (`main/refresh_policy.c:21-27` via
  `rp_change`), not without WRITE10.
- Replug rule (stick 2026-12-20): only a forced request (button, API) or a web/app-side change asks for a replug
  (`rp_replug_request`). The host's own writes never do: it already knows what it wrote, and a desktop OS writes to
  every volume it mounts, so replugging for them looped (mount, write, replug, mount, ...). A host write still
  stamps the coherency re-mount, the re-count, the listing generation and the disk gate's quiet window.
- The host's eject is ignored: `tud_msc_start_stop_cb` returns true and records nothing (`main/usb_msc.c:98`);
  PREVENT/ALLOW MEDIUM REMOVAL is accepted and ignored (`main/usb_msc.c:152`).

Consequence for the design: the ownership gate of section 7.1 is new code. Stage 2 adds it and puts the existing
web upload behind it too, so the old path becomes safe before the new one is built.

### 3.3 Other facts that shape the design

- Restarts: before stage 1 the only firmware restart was the factory reset, which restarted 200 ms after the 15 s
  threshold while the user still held GPIO0 (`main/button.c`, before `f2e7888`). Stage 1 fixed it (section 10).
- Partitions (`partitions.csv`): nvs 24 KiB, factory app 8 MiB (app 1,597,216 bytes at stage 2, 19 % of the
  slot), reserved `font` 3 MiB (unread), coredump 64 KiB, about 4.8 MiB free after 0xB30000. Changing the table
  needs one cable reflash that wipes the settings; by D11 no stage plans one (stage 4 checks whether the bonds fit
  the 24 KiB NVS, section 6.2).
- USB: one firmware build. At rest MSC only (PID 0x4002); CDC is compiled in (`CONFIG_TINYUSB_CDC_ENABLED=y`) but is on the bus only while the pairing window is open (MSC + CDC, PID 0x4003, section 6.3). A dev build may add a CDC console that is always there.
- PSRAM: none is configured in `sdkconfig.defaults`; whether the board has it is not checked here. The design does
  not rely on PSRAM.
- RAM budget (internal DIRAM, 341,760 bytes, shared by static data, IRAM-resident code and the heap; measured with
  `idf.py size`, `size-components`, `size-files`): the heap at run time is what the link leaves, so every static byte
  and every IRAM-placed function is paid out of the radios' and the tasks' memory. State on 2026-12-20: 277 KiB used
  and 64 KiB left at link time (a 16 KiB send buffer then failed during a BLE send); after the budget work 198.6 KiB
  used and 143 KiB left. Done: Wi-Fi/lwIP IRAM speed-ups off, FreeRTOS/ringbuf/heap functions in flash, NimBLE pools
  and controller activities sized for two peripheral links (`sdkconfig.defaults`), `FS_CHUNK` 8 KiB, TinyUSB MSC
  buffer 4 KiB, delete batch 8. The send buffer and work area are static (one writer at a time through the disk
  claim). Boot logs the heap after each subsystem (`heap: after ...`), and a failed NimBLE start or advertising is
  noted in the INFO diag (`B`, `V`). With Wi-Fi: 4 static and 8 dynamic RX buffers, 8 TX, no A-MPDU, 8 KiB TCP
  windows, 6 sockets; the Wi-Fi stack is brought up only when first switched on and is taken down again with diag
  `Z4..`/`Z1..Z3..` and the Wi-Fi failed scene when less than 24 KiB of internal heap would remain, so Wi-Fi can fail
  but never starves BLE. INFO's diag text always ends `h<free>/<largest>/<lowest>` in KiB (measured 67/31 with NimBLE up,
  Wi-Fi off, nothing connected, 2026-12-20). Expected free heap, KiB (estimates from the IDF driver sizes, to be
  replaced by the INFO reading): BLE idle ~75, BLE link and send ~70, Wi-Fi connected idle ~25, Wi-Fi connected with
  a BLE link and a send over BLE ~20, over Wi-Fi ~10. Holding 20 KiB in the last case needs the journal group
  (`MJ_CAP`) halved (12 KiB), which stops a delete or rename of a file larger than about 3 MiB from being
  power-cut-atomic: an owner decision. Not done: sharing the per-function path buffers in `fcommit.c`/`fsio_ff.c` (about
  18 KiB), and the 24 KiB journal (its size fixes the on-card journal area).

## 4. Target module map

### Stays untouched

`refresh_policy.c/.h` (timing rules), `usb_msc.c`'s READ10/WRITE10 sector path and VBUS forcing,
`sdcard.c` mount/remount/serial and the lock rule, `partition_card.c` (until stage 5 widens the accepted types).
In `refresh.c` the replug and remount logic stay as they are. One addition (stage 2, done): an exclusive section,
`refresh_exclusive_begin()` / `refresh_exclusive_end()`, whose detach and re-attach the refresh task executes on its
own thread, built only from calls it already makes: `usb_msc_set_state(MSC_BUSY)` + `usb_msc_vbus(false)` ->
`sdcard_remount()` -> caller's work (on the caller's task) -> `sdcard_remount()` -> hold at least
`rp_replug_hold_ms(RP_REPLUG_HOLD_MS)` -> `usb_msc_vbus(true)` + `MSC_READY`, then mark the change stamps as seen,
exactly as `replug()` and `sd_inserted()` do today. While a section is open the refresh loop does nothing else. The
quiet-window, floor and in-flight rules are not changed.

### Changes

| File | Change | Stage |
|---|---|---|
| `main/usb_msc.c` | Record host eject (START STOP UNIT LoEj=1/Start=0) and PREVENT/ALLOW state; expose `usb_msc_host_released()`; two descriptor sets (MSC only; MSC + CDC for the setup window), switched while VBUS is down (`usb_msc_vbus(false)`) | 2, 6 |
| `main/refresh.c` | `refresh_exclusive_begin/end()` (above); disk generation counter bumped on every exclusive section and on card change (done); also on remount-after-host-write (stage 3, with `listing`) | 2, 3 |
| `main/fsops.c` and callers | Every mutation goes through `fs_claim()`/`fs_release()` = the gate (done): refused with 409 `err.busy_machine` / `err.busy_disk` (web), 503 + Retry-After (WebDAV) | 2 |
| `main/button_policy.*`, `main/button.c` | 2 s = "연결 받기" (window); 5 s web-password clear removed when the web goes | 4, 7 |
| `main/lcd_scene.*`, `main/lcd_render.*`, `main/lcd_ui.c` | Scenes (section 9), done on the `app-link-lcd` branch | 4 |
| `partitions.csv` | Unchanged (D11). Only if stage 4 measures that 8 bonds do not fit the 24 KiB NVS, or stage 8 needs the internal disk | (4, 8) |

### Goes

| What | When |
|---|---|
| `components/setupfile`, `main/setup_apply.*`, card help file, setup-applied banner | Stage 1 (done) |
| `main/sdlog.*` (logs on the card), `/api/diag` | Stage 1 (done) |
| `main/provision.c`, `main/dns_reply.c`, `main/ssid_list.c`, `main/web*.c`, `main/webdav*.c`, `main/api_*.c`, `web/`, `main/netpolicy.c` setup-AP parts, `components/namemap` (web-only), `rename`/`lang`/`ui_lang`/web password settings | Stage 7, after the app path passes the owner's checks |
| `tools/mkcard.py` | Stage 5 (kept as a dev tool until then) |

### New

| Module | Pure / host-tested | Role |
|---|---|---|
| `main/restart_gate.*`, `main/safe_restart.*` | gate pure | Release-before-restart (stage 1, done) |
| `main/disk_gate.*` | pure | May a wireless change start now? Host quiet window, eject, writer token, card state (section 7.1; stage 2, done) |
| `main/proto_frame.*` | pure | Frame encode/decode, version and capability check, error codes (section 5) |
| `main/proto_cmd.*` | pure core with a storage interface | Command handlers; same code for every transport |
| `main/xfer.*` | pure state machine | Send: begin (takes the disk), chunk bookkeeping, inactivity abort, CRC, commit, abort (section 7.3). One implementation for the web upload and every app transport |
| `main/listing.*` | pure core | Paged directory listing with opaque cursor and generation |
| `main/stick_id.*` | pure | ID and colour from the eFuse MAC (section 6.1) |
| `main/pairing.*` | pure window logic | Pairing window, connection codes, bond LRU table (section 7.2) |
| `main/applink_core.*` | OS-free | Links with generations, bonds, window, services; driven by `applink.c` on the device and by `test/host/test_applink.c` and `applink_host` on the host |
| `main/ble_link.c` | NimBLE glue | GATT service carrying frames |
| `main/usb_setup.c` | TinyUSB glue | CDC channel carrying frames during the window |
| `main/wifi_link.c` | glue | TCP carrying frames, authenticated by a paired device's key (stage 6) |
| `main/card_layout.*`, `main/card_prep.*` | layout pure | Card states, profiles, MBR, format (stage 5) |

Dependencies point one way: transports (web, BLE, CDC, TCP) -> `proto_cmd` -> {`xfer`, `listing`, `pairing`} ->
`fsops` (`fs_claim` = `disk_gate` + `refresh_exclusive_*`) / `sdcard` / `usb_msc`. `lcd_ui` reads status only and never takes the SD lock.

## 5. The app protocol

### 5.1 Principles

- One frame format and one command set for every transport. A transport only moves frames.
- Little-endian integers. Strings are `u8 length + UTF-8 bytes`, no NUL. Paths are relative to the disk root,
  `/`-separated, at most 64 bytes, no `.`/`..` segments, no leading `/`; the stick rejects anything else with
  `BAD_PATH`. Names starting with `.` are never listed and cannot be addressed (they are the stick's own, e.g.
  `.hooploop/tmp`).
- Every request gets exactly one response with the same `seq`. Notifications (progress, acks) carry `seq = 0`.
- Version: `PROTO_VERSION` byte in every frame. Capabilities: a 32-bit set in `HELLO`. The app speaks the stick's
  version or refuses with a clear message; the stick never guesses. Rules for change: a new command or a new
  optional trailing field = new capability bit, same version; a changed meaning or layout = new version. The app
  keeps support for the two previous versions (no OTA means old sticks stay in the field).
- Tolerance rules (owner delegated, controller ruling 2026-12-18; the 8-byte header gets no reserved bytes), kept by
  both sides:
  1. A body longer than the command's known fields is accepted and the unknown trailing bytes are ignored (the stick
     does this for requests; the app does the same for responses and notifications). A body shorter than the
     required fields is `BAD_FRAME`.
  2. Unknown `flags` bits in a received frame are ignored; every frame the stick sends has `flags` 0.
  3. An unknown `op` is answered `UNSUPPORTED` (code 2) and the connection stays up with no state change; the app does
     the same for an unknown notification kind (it ignores it). Unknown capability bits in HELLO are ignored.
  The security-relevant commands (IDENTIFY and pairing, APP_KEY_SET, WIFI_SET, CARD_PREPARE and its confirmations,
  FORGET_ALL) still validate every field they know exactly (lengths, ranges, 0/1 values); tolerance applies only to
  bytes after the known fields.

### 5.2 Frame

```
offset size field
0      1    ver      PROTO_VERSION (1 for the first release)
1      1    op       command (requests) or op | 0x80 (responses), 0x7F = notification
2      2    seq      request id chosen by the app, echoed in the response; 0 for notifications
4      1    status   0 in requests; result code in responses (5.4)
5      1    flags    bit0 = more frames follow for this response (multi-frame), others 0
6      2    len      body length in bytes
8      len  body
```

Maximum body: 1024 bytes for control frames. A list page holds up to 16 entries and fewer when they would not fit
in one body (`listing.c`), so responses are single frames; `flags.bit0` stays reserved for later. File data does not travel in control frames (5.5).

### 5.3 Commands

Auth column: `open` = allowed on an unencrypted link; `window` = allowed unbonded only while the pairing window is
open; `bonded` = encrypted link from a bonded device (BLE), an authenticated session (Wi-Fi), or the setup channel
while its window is open (USB).

| op | Name | Auth | Request body | Response body |
|---|---|---|---|---|
| 0x01 | HELLO | open | app proto min/max (u8,u8), app caps (u32), platform word (str, e.g. "iPad", never a user name) | stick proto (u8), stick caps (u32), firmware version (str), stick ID (str 4), colour index (u8), name (str ≤16), pairing open (u8) |
| 0x02 | INFO | bonded | – | disk kind (u8: 0 none, 1 card, 2 internal), card state (u8, 5.6), total bytes (u64), free bytes (u64), generation (u32), bond count (u8), busy (u8: 0 free, 1 other device, 2 machine), busy platform word (str), Wi-Fi state (u8) |
| 0x03 | IDENTIFY | window | – | – (LCD: the ID on the accent blue, alternating with the white ID on black; LED blinks blue; 3 s) |
| 0x04 | RENAME | bonded | name (str ≤16 bytes) | – |
| 0x05 | OPEN_PAIRING | bonded | – | seconds left (u16); opens the 5-minute window |
| 0x06 | FORGET_ME | bonded | – | – (deletes this device's bond after the response) |
| 0x07 | FORGET_ALL | bonded | – | – (deletes all bonds, keeps files and name, opens the window) |
| 0x10 | LIST | bonded | folder (str, "" = root), cursor (8 bytes, zero = start), flags (u8: bit0 recursive "other places" view) | generation (u32), total entries in folder (u32), next cursor (8 bytes, zero = end), count (u8 ≤16), entries: {name (str), size (u32), kind (u8: 0 file, 1 folder), fat time (u32, FAT date<<16 \| time, 0 = unknown)} |
| 0x11 | STAT | bonded | path (str) | exists (u8), size (u32), fat time (u32), generation (u32). The read-only "다시 확인": never writes, never detaches |
| 0x12 | DELETE | bonded | count (u8 ≤32), paths (str × count) | generation (u32), free bytes (u64), per path result (u8 × count) |
| 0x13 | MOVE | bonded | count (u8 ≤32), {from (str), to folder (str)} × count | generation, per item result |
| 0x20 | SEND_BEGIN | bonded | path (str, app-decided, folder must exist or be `EMB/Embf`), size (u32), crc32 (u32), on-conflict (u8: 0 fail `EXISTS`, 1 replace, 2 add " (n)") | xfer id (u8), max chunk (u16), window bytes (u16), resume offset (u32, 0 for a new transfer) |
| 0x21 | SEND_STATUS | bonded | xfer id | contiguous bytes received (u32), state (u8) |
| 0x22 | SEND_COMMIT | bonded | xfer id | receipt: stored path (str), bytes (u32), crc32 (u32), generation (u32) |
| 0x23 | SEND_ABORT | bonded | xfer id | – |
| 0x24 | TEST_FILE | bonded | folder (str) | receipt (as SEND_COMMIT) of a small file the stick writes itself (`TEST.TXT`, 36 bytes) |
| 0x30 | WIFI_SET | bonded | ssid (str ≤32), password (str 0 or 8..64) | – (stored in NVS, never echoed) |
| 0x31 | WIFI_ENABLE | bonded | on (u8) | state (u8) |
| 0x32 | APP_KEY_SET | bonded | key (32 bytes, app random) | – (stored with this bond; used by the Wi-Fi transport, 5.7) |
| 0x40 | CARD_STATE | bonded | – | state (u8, 5.6), card bytes (u64), exposed bytes (u64), profile (u8) |
| 0x41 | CARD_PREPARE | bonded | profile (u8: 0 default FAT32 4 GiB, 1 old machine FAT16 1.9 GiB), confirm (u32 = card size in MiB as the app showed it), erase (u8: 1 = the person confirmed that files on the card may be erased, else 0) | state (u8). `EXISTS` when the card holds files and erase is 0 (counted with the host away, review-4 S5; on a FAT/exFAT card the stick cannot mount, any root entry but the label, review-5 MUST-2); the body then is files (u32), folders (u32), flags (u8: bit0 = "or more", the count stopped at 5000 entries; bit1 = unknown contents: a volume the stick cannot mount, or a card with no FAT/exFAT volume that is not blank, counts 0; blank = LBA 0, 1, 2048 and the last LBA each all 0x00 or all 0xFF, only such a card formats with erase = 0). With erase = 1 and the size confirmed the format runs whatever the card held (FAT12/16/32, exFAT, GPT, anything); `BAD_FRAME` when the size does not match, nothing written |
| 0x42 | READ_TEST | bonded | start (u8: 1 start, 0 result) | result (u8: 0 running, 1 read the list, 2 not read in 60 s) |

Notifications (op 0x7F, body starts with a kind byte): `SEND_ACK {xfer id, contiguous bytes}`,
`PHASE {kind, phase, percent}`, `DISK_CHANGED {generation}`, `PAIRING {open, seconds}`.

### 5.4 Result codes

| Code | Name | Meaning / what the app does |
|---|---|---|
| 0 | OK | |
| 1 | BAD_FRAME | Malformed frame or body |
| 2 | UNSUPPORTED | Unknown op or capability not present (old stick); app shows "스틱 프로그램이 오래됐어요" only if it needed it |
| 3 | VERSION | No common protocol version |
| 4 | NOT_PAIRED | Command needs a bonded/authenticated link |
| 5 | PAIRING_CLOSED | IDENTIFY/pairing outside the window |
| 6 | – | Retired in version 2 (was LOCKED_OUT; no lockout) |
| 7 | WRONG_LINK | Not allowed on this link (key, Wi-Fi password, pairing and forget-all on Wi-Fi; everything but HELLO, INFO, APP_KEY_SET, WIFI_SET, WIFI_ENABLE on the USB cable) |
| 10 | BUSY_MACHINE | The machine wrote within the quiet window (3 s) and has not ejected. For SEND_BEGIN the app asks again about once a second for up to 15 s (a refusal stored nothing), then shows a manual "다시"; other commands are never repeated automatically |
| 11 | BUSY_OTHER_DEVICE | Another device holds the writer lock; body carries its platform word |
| 12 | BUSY_STICK | The stick itself is busy (card preparation, remount, replug) |
| 20 | NO_CARD | No card and no internal disk |
| 21 | CARD_NEEDS_PREP | A card is present but not prepared (state in 5.6) |
| 22 | CARD_ERROR | Card I/O failed |
| 23 | NO_SPACE | Not enough free space: checked at SEND_BEGIN (size + 1 MiB headroom, `FS_HEADROOM`, before anything is written); a write that still runs out aborts the transfer |
| 24 | – | Reserved (was TOO_LARGE for a staging area; D11 removed it. The only size limit is the card's free space) |
| 30 | BAD_PATH | Path syntax, length, hidden name, or folder outside the rules |
| 31 | NOT_FOUND | |
| 32 | EXISTS | Target exists and on-conflict = fail. For CARD_PREPARE without the erase confirmation: the card holds files; the body carries the counts (5.3) |
| 33 | BAD_CURSOR | Cursor from another generation; app restarts the list at the top |
| 40 | XFER_UNKNOWN | No such transfer (aborted, timed out after 10 s without data, or the link dropped) |
| 41 | XFER_INCOMPLETE | Commit before all bytes arrived; body carries contiguous bytes |
| 42 | CRC_MISMATCH | Size or whole-file CRC differs; the temp file is deleted, nothing appears under the name |
| 50 | INTERNAL | Bug; logged on the console |

### 5.5 File data, MTU and chunking

- BLE: data goes on its own characteristic (write without response), each write = `xfer id (u8) + offset (u32) +
  bytes`. Control frames go on the command characteristic (write with response) and come back on the response
  characteristic (notify). Assumed ATT MTU: the stick offers 517; it must work at 185 (iOS typical), i.e. 182
  bytes of payload per write, 177 of file data. `max chunk` in the SEND_BEGIN answer = negotiated MTU - 3 - 5.
- Flow control: the app keeps at most `window bytes` (default 8 KiB) unacknowledged. The stick sends `SEND_ACK`
  every 4 KiB of contiguous data and whenever a gap appears (the offset tells it). Out-of-order or duplicate
  chunks are dropped; the app resends from the acknowledged offset.
- Lifetime: a transfer lives from SEND_BEGIN to SEND_COMMIT, SEND_ABORT, 10 s without a chunk, or the end of the
  link, whichever comes first. Gaps inside a live link are repaired from the acknowledged offset. There is no
  resume across a reconnect: the disk must go back to the machine when the link ends (D11), so a dropped link
  aborts and the app starts that file again with a new SEND_BEGIN (the resume offset in the answer is always 0;
  the field stays for a later version).
- Integrity: BLE already has a link-layer CRC and, when encrypted, a MIC. The whole-file CRC-32 catches logic and
  card write errors; size and CRC are checked on the temp file before the rename, so a wrong file never appears
  under its name.
- Card writes: chunks go straight to a temp file on the card while the disk is detached (section 5.8). Writes are
  gathered into 16 KiB blocks (as `fsops` does today) so a slow card is not hit per BLE packet.
- USB setup channel and Wi-Fi: the same frames on a byte stream (CDC-ACM; TCP; the header's `len` delimits them). File data
  uses SEND_CHUNK as a frame op (0x25, body = xfer id + offset + bytes, up to 1019 bytes) because those transports
  have no separate characteristic. Same acks. As built, frames go on the stream as they are (no length prefix).

### 5.6 Card states (stage 5; until then only 0, 1, 7)

0 NO_CARD, 1 OK, 2 UNREADABLE, 3 EXFAT_OR_NTFS, 4 FAT_NO_TABLE, 5 OTHER_TABLE, 6 TOO_BIG (accepted type, larger
than the profile), 7 FS_BROKEN. Everything except OK maps to `CARD_NEEDS_PREP` or `CARD_ERROR` for file commands.
A card that is in the slot but whose volume is not usable reports the class of its type and size (2 to 6, classified by the refresh task on the open mount) so the app can offer to prepare it; 7 only when the type and size are acceptable and the file system itself did not hold up (`card_state_report`).

### 5.7 Transports

| Transport | When | Carries | Authentication |
|---|---|---|---|
| BLE GATT | Always on (advertising), stage 4 | Command, response (notify), data characteristics in one 128-bit service; an open INFO-style read is HELLO only | LE Secure Connections, passkey shown on the LCD, IO capability DisplayOnly (MITM protection). Command/data characteristics require an encrypted, authenticated link |
| USB setup channel | Only during the "연결 받기" window, stage 6 | CDC-ACM interface beside MSC (driverless on Windows 10+, macOS, Linux), plain frames (the header's `len` delimits them) | The window itself (physical access: the button or a stick with no bonds). Pairing over USB stores an app key (APP_KEY_SET) instead of a BLE bond |
| Wi-Fi | Off by default; only after WIFI_ENABLE from a bonded device, stage 6 | TCP on the local network, plain frames (the header's `len` delimits them) plus a 16-byte tag, mDNS name `stick-<id>` | Session handshake with a paired device's app key: app sends device id + nonce, stick sends nonce, both prove the key with HMAC-SHA-256; frames then carry a truncated HMAC (or AES-CCM if the review prefers). Connections from non-local addresses are refused |

The Wi-Fi transport exists so a desktop without Bluetooth can send fast after a one-time USB setup; on phones BLE
is enough.

### 5.8 Direct to the card, no staging (D11)

Decision (owner, 2026-12-17): a received file is written straight to the card, with the disk detached from the
machine for the whole reception. Considered and dropped: a 2 MiB flash staging partition (receive into flash, copy
to the card in one short detach at commit), and receiving into RAM. Why this one:

- Simplest to verify: one path (detach, write, check, rename, re-attach) instead of two copies of the data and a
  partition to manage; the web upload already works this way minus the detach.
- No flash wear: a staging area would be erased and rewritten for every file sent.
- No size limit other than the card's free space (no `TOO_LARGE`).
- No partition change, so no settings-wiping cable reflash for this reason.

The cost is that the machine loses the disk for the whole reception (seconds over BLE, a few tenths over Wi-Fi)
instead of only the copy. The machine sees the same unplug/plug-in it already sees for a replug.

Consequences, built in stage 2 (web) and stage 3 (`xfer`, shared by the web upload and every app transport):

1. Ownership is taken at SEND_BEGIN (web: when the upload request arrives): `fs_claim()` runs the gate and, if it
   says GO, detaches the host. If the host wrote within the 3 s quiet window the answer is `BUSY_MACHINE` (web:
   409 `err.busy_machine`) and nothing on the card changes.
2. The disk is re-attached exactly once at the end, after commit, abort, CRC failure, card error, the 10 s
   inactivity timeout or the end of the link (`fs_release()` on every path; host tests check the balance). The web
   upload relies on the HTTP server's 5 s receive timeout (WebDAV PUT retries it 5 times) for the same purpose.
3. Free space is checked at SEND_BEGIN (size + 1 MiB headroom, `FS_HEADROOM`) and answered with `NO_SPACE` before anything is
   written.
4. The file is written under a temporary name in the target folder and gets its real name only after size and
   whole-file CRC match on the bytes read back from the card. The procedure, its records and what a power cut at any
   point leaves are in 5.9 (review-2 M1/M2 replaced the earlier `.hooploop/tmp` design, whose cross-folder rename
   could leave two entries on one cluster chain, and whose replace could lose both files).
5. FatFs writes are flushed before the re-attach: every step ends in close/rename/unlink, which run FatFs's
   `sync_fs`, and the re-attach re-mounts (dropping a now clean cache) before VBUS comes back. A re-mount that fails
   presents no medium, never a READY drive without a readable card (review-2 M4).
6. The LCD shows receiving progress while detached (arrow-up + percent, section 9), so a person at the machine
   sees why the disk is gone. Stage 2 keeps today's purple LED for the web upload; the LCD screen comes with stage 3.
7. A batch holds one detach: several files sent in a row by one app session, or a DELETE/MOVE of up to 32 paths,
   are inside one exclusive section (claims nest per task; WebDAV MOVE/COPY already does this in stage 2). The app
   opens a batch with the first SEND_BEGIN and ends it with the last commit; 10 s without a command also ends it.

### 5.9 Storage: file commit, directory changes, power cuts (review-4; `main/fcommit.c`, `main/mjournal.c`)

**The rule.** After a power cut at any sector write, and after a torn sector (half written, all 0xFF, all 0x00), the
next mount leaves every design intact under exactly one name (a replace: the old design or the new one, never
neither, never a mixture), no two directory entries on one cluster chain, no folder with garbage entries, and none of
the stick's work files. Proved on ESP-IDF's own `ff.c` with this project's options over a RAM disk that cuts or tears
the n-th sector write, for every n, then a second cut inside the recovery (`test_fcommit`, `test_dirops`,
`test_review3`, `test_review4`; the torn sweeps are `ctest -L long`), checked by an independent FAT checker.

**Three mechanisms, nothing else.**
1. *The host is detached for every stick write* (7.1): one writer at a time on the FAT, the volume re-mounted after.
2. *A metadata redo journal* under FatFs (`mjournal.h`): every single-sector write (FAT, directory, FSINFO) of one
   FatFs call is held in RAM and committed as a group: images, the homes' pre-images and a header with their CRC go
   to a 50-sector area in the gap before the partition, then the homes, then the header is cleared, each step synced.
   Each FatFs call is therefore all-or-nothing, in order, and a torn metadata sector is never seen. Before replaying,
   the mount checks that the homes look like a cut of that group (a prefix of new images; at most one sector that is
   new bytes up to some byte and old after it, all 0x00/0xFF or unreadable; the rest equal to their pre-images); a
   card changed elsewhere since the cut keeps its changes and the journal is discarded (logged: check the card on a
   PC). This holds for one-sector groups too (review-5 MUST-1). Cost: about 6 % more sector writes per send plus one
   multi-sector pre-image write per group, 24.5 KiB RAM.
3. *No folder grows inside a FatFs call* (`make_room`): FatFs links a new folder cluster before zeroing it, so before
   any entry is added the folder is given room for every entry the step and its recovery may add, by
   `fsio_dir_extend`, which zeroes a free cluster before linking it. The mount's own folders go through it too.

**A send.** `SEND_BEGIN`: room in the folder, then the hidden temp `~HL<id>.NEW` in the target folder. Chunks are
written to it; `f_close` (= `f_sync`) puts data, FAT and entry on the card; the temp is read back and its CRC checked.
`SEND_COMMIT`, in one lock hold, the name checked on the volume as it is now: new name: `f_rename(temp, NAME)`.
Replace: `f_rename(NAME, ~HL<id>~NAME)` (the old design parked under a name that says where it goes back),
`f_rename(temp, NAME)`, `f_unlink(parked)`. Each `f_rename` is one journal group, so it lands whole. MOVE, rename
(also a case-only one), mkdir and delete are one FatFs call each after `make_room`.

**Recovery, by name only** (every mount before the host sees the disk, and before the host gets the card back when a
step failed). In every folder down to 8 levels (sends deeper are refused): a parked `~HL<id>~NAME` goes back to NAME
if NAME is free, else it is unlinked; every `~HL<id>.NEW` is unlinked. That is the whole table:

| Cut after | On the card | Recovery | Result |
|---|---|---|---|
| begin, chunks, close | temp | unlink temp | old design (or nothing) |
| NAME -> parked | parked, temp | parked -> NAME, unlink temp | old design |
| temp -> NAME | parked, NAME (new) | unlink parked | new design |
| unlink parked | NAME (new) | nothing | new design |

A failed step is never taken at its word (FatFs may still write its window): the folder is cleaned by name and the
outcome read from the card (the new file under the name is a saved design, review-4 S2). Work names are reserved: never listed, addressed, moved or deleted by the app.

**Not protected.**
- *A cut during a commit, then the card put in a PC before the stick.* The PC sees the leftover work file (a hidden
  temp or `~HL<id>~NAME`) and, if the cut fell inside a journal group, the stick's last FAT/directory change not yet
  applied. If the PC changes the card, the journal check discards the stale group, and that group stays as the cut
  left it: a move cut between its two folder sectors leaves two names on one chain. A PC that writes over a torn
  (all 0xFF) FAT or folder sector before the stick repairs it cannot be undone. User guidance: **after the stick lost power during a send, plug the
  card back into the stick (and let it start) before putting it into a computer.**
- Multi-sector writes torn (file data, a new folder's zeroing): written before anything points at them.
- Cards that reorder writes across a completed busy wait, or damage neighbouring sectors of the erase block on power
  loss: no FAT-level design can defend against that.

**Card faults and swaps.** The write probe at mount answers READ_ONLY for a card that refuses writes; a card pulled
during a send aborts it and the drive shows "no medium"; a card swapped while powered is found by the 2 s poll, the
host gets UNIT ATTENTION, the old card's upload is forgotten (7.1, review-3 I2).

**Stack.** Recovery and the commit run under the SD lock without recursion, buffers static; `tools/stack_gate.py`
checks each task's deepest storage chain on the real build (limit 60 %), `stack_mark()` logs the device high-water.

## 6. Pairing, bonds and identity

### 6.1 Stick ID and colour

- Derived, not stored: `h = SHA-256("silbap-stick-id" || base MAC from eFuse)`. ID = `h[0..3]` as a 32-bit number
  mod 810000 (= 30^4) written as 4 symbols of the 30-symbol alphabet `23456789ABCDEFGHJKMNPQRTUVWXYZ` (digits 2-9
  and the letters without `I L O S`: `0 O`, `1 I L` and `5 S` look alike on a small panel). Proposed; frozen in stage
  4 with a host test, never changed afterwards because the ID must stay stable. Colour = `h[4] % 8` into a fixed
  8-hue table shared with the app.
- Survives factory reset and reflash by construction (D8); costs no NVS. Collisions are possible (0.006 % for 10
  sticks in range); the colour, IDENTIFY and the passkey disambiguate.
- The user-given name (≤16 bytes UTF-8) is in NVS and is wiped by factory reset.

### 6.2 Bonds and connections

- NimBLE bond store in NVS (24 KiB today; stage 4 measures 8 bonds in it and asks for a partition change only if
  they do not fit, D11). Max 8 bonds. Our own table in NVS records, per bond,
  the last-used counter, the platform word and the optional app key. When a ninth device pairs, the least recently
  used bond is deleted first (NimBLE's own "full" behaviour is to fail; we evict before it does).
- 2 simultaneous connections; 1 writer token (SEND_BEGIN..commit/abort, DELETE, MOVE, CARD_PREPARE; the web
  upload holds the same token). The second
  device can LIST/STAT/INFO but gets `BUSY_OTHER_DEVICE` for writes.
- Idle connection timeout 60 s; the app never holds a connection in the background.

### 6.3 Pairing window

- Opens: first boot with zero bonds (5 minutes from power-on), BOOT 2 s (5 minutes), OPEN_PAIRING from a bonded
  device (5 minutes), FORGET_ALL.
- While open: advertising carries the "pairing open" flag; unbonded devices may HELLO and IDENTIFY; the USB setup
  channel is enumerated (D7).
- Connection code: generated per attempt by the stick (random 000000-999999, never the same as the last one), shown
  big on the LCD until success, failure or 60 s. A wrong code, a cancel or a timeout stores nothing and the window
  stays open; there is no lockout (owner, 2026-12-17). A ninth device's pairing evicts the least recently used BLE
  bond only when its keys are stored (NimBLE's store-full callback, `ble_link.c` `store_status`).
- Closed: new bonds are refused; existing bonds reconnect silently. The USB setup channel is removed (re-enumerate
  as MSC only). The window closes when: a BLE bond completed; the USB setup finished (APP_KEY_SET stored on the USB
  link, then the app closes the port = DTR drops; a setup that stored no key does not close it); 5 minutes passed; a
  short press; a factory reset. A passkey in progress is not cut off by the short press or the USB end.
- Device shape (owner, 2026-12-18). Two descriptor sets, both with the same MSC interface (number 0, EP1):
  MSC only (VID 0x303A, PID 0x4002, bcdDevice 0x0100, class 0, the set the machines have always seen) and MSC + CDC
  (PID 0x4003, bcdDevice 0x0101, IAD class). The PID differs on purpose: esp_tinyusb's own comment warns that a
  changed interface set under one PID can break Windows (the driver set is cached per VID/PID). TinyUSB opens class
  drivers per interface of the configuration descriptor at SET_CONFIGURATION, so CDC compiled in but absent from the
  MSC-only descriptor is never opened and its callbacks never fire (`usb_setup.c` also ignores them unless the
  composite shape is enumerated). Switching descriptors is `tinyusb_set_descriptors()` (esp_tinyusb, rewrites its static
  table) called from `usb_msc_vbus(false)`, i.e. while the bus is down; the full uninstall/install is not used
  (`tusb_teardown` is a stub in this IDF). The switch is the existing replug and nothing else: `refresh.c` takes the
  bus down through `bus_off()` (shape chosen from the window state), waits `RP_REPLUG_HOLD_MS`, `usb_msc_vbus(true)`
  (new enumeration, host-release flags cleared). A mismatch between window and shape is put right by one such replug
  from the refresh task, when `dg_decide()` (the send-time detach rule) says GO: never within 3 s of a host write,
  never within 1 s of a read (a polling host stops counting after 10 s), never while a web stream is open. If the
  machine is writing when the button is pressed: the window (BLE pairing, LCD) opens at once, the USB setup channel
  appears when the write has been quiet for 3 s; there is no forced cut, so the wait is bounded by the machine's own
  write. The same gate delays the switch back after the window closes (CDC then still on the bus, answering
  `PAIRING_CLOSED`). Leaving the composite shape ends the USB link.

### 6.4 Factory reset

Wipes: the NVS namespace (Wi-Fi, web password while the web exists, name, app keys), all BLE bonds, the clock floor.
Keeps: stick ID (derived), the card's files and format. Then the release-before-restart rule (section 10).

## 7. State machines

### 7.1 Disk ownership (the gate)

Inputs: `last_host_write` (WRITE10 stamp, exists), `last_host_read` (READ10 stamp, exists), `host_released`
(eject seen since the last enumeration, new), writer lock, card state. Constants: `Q_WRITE = 3000 ms` (same value
as `QUIET_MS`).

Decision `dg_decide(in, now)` (`main/disk_gate.c`, pure, host-tested in `test/host/test_disk_gate.c`), run by the
refresh task at the moment of the detach (SEND_BEGIN, DELETE, MOVE, TEST_FILE, CARD_PREPARE, and from stage 2 every
web mutation and upload):

| Condition (first match wins) | Result |
|---|---|
| card state not OK | `NO_CARD` / `CARD_NEEDS_PREP` |
| refresh is mid-remount/replug, card prep running, or a web read streams a file (`fs_inflight()`) | `BUSY_STICK` |
| writer token held by another task/device | `BUSY_OTHER_DEVICE` (refused, not queued: the second writer retries) |
| host released (eject) | GO |
| host wrote within `Q_WRITE` | `BUSY_MACHINE` |
| otherwise | GO (reads alone never block; the detach closes the machine's list, the app warns once) |

States of the disk:

| State | Host sees | Enter on | Leave on |
|---|---|---|---|
| ATTACHED | disk READY | boot with card, re-attach done | gate GO -> DETACHING; card removed -> NO_MEDIUM |
| DETACHING | NOT READY, then unplug (VBUS off) | gate GO | remount done -> EXCLUSIVE |
| EXCLUSIVE | nothing (unplugged) | remount done | work done (or failed) -> REATTACHING |
| REATTACHING | nothing, then plug-in | work done | hold ≥ 500 ms elapsed, VBUS on -> ATTACHED (generation + 1) |
| NO_MEDIUM | medium not present | card removed / no card | card inserted and mounted -> ATTACHED |

Host state (`dg_host_t` in `usb_msc.c`): eject (START STOP UNIT LoEj=1 Start=0) or ALLOW after PREVENT sets
"released"; a WRITE10, a start/load, or our own VBUS-on clears it.

Rules: one exclusive section at a time; the refresh task executes the detach and re-attach (no other task drives
VBUS); the writer's work runs on its own task; a failed write still re-attaches (straight-line, like `replug()`);
the generation number goes up after every exclusive section and every card change (stage 2) and, from stage 3,
after every remount that followed a host write; `DISK_CHANGED` is notified.

### 7.2 Pairing window

| State | Event | Next | LCD |
|---|---|---|---|
| CLOSED | BOOT 2 s / OPEN_PAIRING / FORGET_ALL / boot with no bonds | OPEN (5 min) | chain + ID + ring |
| OPEN | central starts pairing | PASSKEY | lock + 6 digits |
| PASSKEY | correct | CLOSED (bond stored) | check + ID, 3 s |
| PASSKEY | wrong code, cancel | OPEN | X, 2 s |
| PASSKEY | 60 s, no answer | OPEN | |
| OPEN | 5 min elapsed | CLOSED | idle |
| any | factory reset | (restart) | release prompt |

The USB setup channel follows OPEN/PASSKEY = enumerated, CLOSED = not enumerated (the shape rules in 6.3); the
protocol answers `PAIRING_CLOSED` on it from the moment the window closes, before the re-enumeration.

### 7.3 Send (stick side, per transfer)

| State | Event | Next | Notes |
|---|---|---|---|
| IDLE | SEND_BEGIN, gate not GO | IDLE | `BUSY_*`; nothing written; the app's "다시" repeats SEND_BEGIN |
| IDLE | SEND_BEGIN, no space | IDLE | `NO_SPACE` (size + 1 MiB headroom, `FS_HEADROOM`) |
| IDLE | SEND_BEGIN, gate GO | RECEIVING | writer token taken, host detached, temp file created; LCD arrow-up 0 % |
| RECEIVING | chunk at the contiguous offset | RECEIVING | written through a 16 KiB buffer; ack every 4 KiB; LCD percent |
| RECEIVING | all bytes | COMPLETE | temp file closed (FatFs synced) |
| RECEIVING / COMPLETE | 10 s without data, SEND_ABORT, link lost, new BEGIN | IDLE | temp deleted, host re-attached once |
| RECEIVING | card error | IDLE | `CARD_ERROR`, temp deleted (or removed at next mount), host re-attached |
| COMPLETE | SEND_COMMIT, size or CRC bad | IDLE | `CRC_MISMATCH`, temp deleted, host re-attached |
| COMPLETE | SEND_COMMIT, size and CRC match | IDLE | rename to the path (on-conflict rule), host re-attached (outermost claim), receipt (stored path, bytes, CRC, generation); LCD check + name 3 s |

A power cut in any state is finished or rolled back by the next mount's recovery before the drive is presented
(5.9): the machine sees either the old file or the new one under the name, never neither and never a torn one.

The app marks a design "보냄" only from the receipt. After an unclear end (disconnect during commit) the app calls
STAT on the path ("다시 확인") and compares size; it never resends by itself.

## 8. App-side rules this firmware relies on

- Placement: JEF -> `EMB/Embf/<name>`, everything else -> `<name>` at the root. The stick pre-creates `EMB/Embf` on
  an empty card (exists: `refresh_prepare_sd`) and also on demand before a commit into it.
- Names: the app proposes the machine-visible name; on-conflict chosen by the app; the receipt says what was stored.
- First connection: TEST_FILE, then show the receipt and "기계에서 USB 열기".
- LIST restarts at the top on `BAD_CURSOR` or a changed generation; never shows a mixed list.

### 8.1 Screen contract for preparing a card (for the app team; words only)

Owner decisions 2026-12-18: any card can be formatted from the app, in the format the person chooses; the app asks
twice when something would be lost; the buttons follow the app's ordinary confirmation dialog (its shared dialog
primitive and each platform's convention), like every other confirmation in the app. The firmware stays one command
(CARD_PREPARE); the two steps are the app's.

- **Profile choice.** Two rows, always both offered, whatever the card is and whether or not a machine-read test
  failed: "default" with the secondary line "FAT32 4 GiB", and "old machines" with the secondary line "FAT16 1.9 GiB".
  The person picks; the app never picks for them. The card size shown (MiB for `confirm`) is the one CARD_STATE gave.
- **Sending without files at risk.** An empty card, a card that needs preparing and holds nothing, or a blank card:
  send CARD_PREPARE with erase = 0 right after the profile choice. No second dialog: there is nothing to lose.
- **When the answer is `EXISTS`** (the body says what the stick found): show what will be erased, with the chosen
  format. Counts: "N files and M folders"; with the "or more" flag: "N or more"; with the "unknown contents" flag
  (a card the stick cannot read): say the contents are unknown and may include files, and give no number.
- **First dialog:** what will be erased (the count or the unknown contents) and the chosen format, with the cancel
  action and an erase action; the erase action is styled as destructive.
- **Second dialog**, only after the first erase action: says this cannot be undone. Same buttons, erase action
  destructive. Only after its OK does the app send CARD_PREPARE again, with erase = 1 and the same profile and
  size. Cancelling at either dialog sends nothing and the card is untouched.
- **Where it is offered:** the format entry is offered on Bluetooth and on Wi-Fi, never over the USB cable (owner,
  2026-12-18; the cable only hands over the Wi-Fi details). Same two dialogs and same commands on both links.
- **No Undo, anywhere.** The app offers none after the format.
- **After OK:** show progress while the stick works (the machine loses the disk meanwhile), then the READ_TEST flow.
  Errors: `BUSY_MACHINE` (manual retry), `BUSY_OTHER_DEVICE`, `BUSY_STICK`, `CARD_ERROR` (the card may now need
  preparing again; offer it again), `WRONG_LINK` (the cable never formats: use Bluetooth or Wi-Fi), `BAD_FRAME` (the size shown was out
  of date: refresh CARD_STATE and ask again from the first dialog).
- The stick's button never formats and never touches the card's files; factory reset keeps files and format.

## 9. Button, LCD and LED

The LCD uses few words (round-2 set, owner 2026-12-20, replacing the no-words rule of 2026-12-17): the product name
"HoopLoop Stick", the 4-character stick ID in **white on every stick** (the colour index stays in the advertising data
and the HELLO reply for the app, the LCD no longer uses it), the 6-digit connection code, numbers with units
("38", "12 GB free", "64%", "640 / 1000 KB"), an ASCII file or Wi-Fi network name, status icons and one 4 px accent
line for time or progress. At most one hero, two secondary lines and the status icons per picture. Every picture differs from every other one in shape, not only
in colour (`tools/lcd-preview` renders them all, also in greyscale, from the firmware's own drawing code, and
`test_lcd_render.c` fails if two scenes look alike without colour). Landscape 160x80 and portrait 80x160, each
turned both ways (rotation 0..3). The font holds the space, % - . / 0-9 : ? A-Z a-z (69 glyphs, 2208 bytes); a name with any other byte is not
shown (a file shows a file icon and its extension instead, a network name shows nothing).

### 9.1 Who draws what

`lcd_scene.c` (pure, `test_lcd_scene.c`) picks exactly one scene from inputs and events by the priority below and
derives the LED pattern from that scene. `lcd_render.c` (pure, `test_lcd_render.c`) draws a scene into RGB565
bands. `lcd_ui.c` is the only task that touches the panel and the LED (`led_set()` is called nowhere else):
every 50 ms it gathers the inputs, asks for the scene, draws it when it looks different, sets the LED and the
backlight. Other code pushes state with `lcd_ui_set_link/busy/error/card_read_only`, events with `lcd_ui_event`
and the button with `lcd_ui_button/short_press`. The card and Wi-Fi are sampled by the task itself, cached (no NVS
polling; the rotation is read once and saved when it changes). Where the events come from: done / failed from the
protocol core when a send ends (`alc_env_t.send_ended`: committed, or ended any other way: CRC mismatch, abort, link
loss, idle timeout, restart); connected / wrong code from the BLE glue at the end of a passkey pairing (a cancel ends
in a disconnect and shows nothing); Wi-Fi failed from `netif.c`, once per run of failed joins; card read-only from
the mount's write probe.

Where the round-2 texts come from (no new polling of the card or the network; nothing walks the card from the LCD
task):

| Input | Source | Unknown shows |
|---|---|---|
| paired-app count | `alc_view()` (bond table, core lock), pushed by `applink.c` every `SCREEN_MS` | - (0 = the "hold 2 s" hint) |
| file count | the refresh task's own count, `refresh_status()` (`n+` when the walk stopped early or a folder was not read) | no number |
| free space | `sdcard_free_try()`: FatFs's known value, false at once when the SD lock is busy; tried every 10 s, last answer kept | no text |
| Wi-Fi bars / name | `net_rssi()` every 2 s while online; `net_ssid()` (the saved name, never the password) | bars grey / no name |
| received file, bytes | `alc_view()`: the receiving link's path (last part) and `xfer` have / size | no name / no byte line |
| card size, format written | `card_prep_card_bytes()` (CSD, else the raw classification's size), `card_prep_profile_running()` | no line |

Rounding: free space in decimal units rounded down ("12 GB" from 10 GB up, "9.9 GB" from 1 GB, else "N MB"), so it
never promises more than there is; card size rounded to nearest ("256 GB", "4.0 GB"); bytes received rounded down
and the size rounded up, in KB below 1 MB, "0.6 / 2.4 MB" below 10 MB, whole MB above (`lcd_scene.c`
`ls_fmt_*`, pinned in `test_lcd_scene.c`).

### 9.2 Button (D7); the one place the timings are written: `button_policy.h`

| Held | What the LCD shows | What happens |
|---|---|---|
| short press (released in [50 ms, 1 s)) | pairing window or code on the glass: the picture turns 90 degrees and the rotation is saved (NVS key `rot`). Otherwise the refresh arrow for 1 s | otherwise: forced refresh of the disk |
| [1 s, 2 s) | blue ring filling | - |
| 2 s | pairing window picture (B) | the 5-minute pairing window opens, once per press |
| [2 s, 8 s) | whatever the stick was showing | letting go does nothing |
| [8 s, 15 s) | red ring filling, the seconds left (7 to 1) | letting go cancels |
| [15 s, 20 s) | full red ring draining over the 5 s + the let-go icon (two chevrons over a dot) | **releasing here runs the factory reset** (erase, then `safe_restart`) |
| 20 s and longer | the scene the stick would show anyway | the reset is cancelled; releasing does nothing |

Nothing is erased while the button is down. The erase and the restart are one path: `button.c` `factory_reset()`
(settings, app-link bonds/keys/name, rotation) then `safe_restart()`, which hooks any "finish or abort what is in
flight" step. Every restart the firmware starts goes through `safe_restart()`; while GPIO0 is still low it shows the
let-go picture (section 10).

### 9.3 Scenes, LED and durations

| Scene | Picture | LED | Duration |
|---|---|---|---|
| Boot | logo placeholder (48x48 neutral mark) + three dots | yellow | until the system reports in (at least 0.8 s, at most 3 s) |
| Idle | "HoopLoop Stick" + status icons (phone outline = paired, filled = connected; Wi-Fi bars; card) on top, the ID large, below it the files and free space, or with no paired app the hint "hold 2s -> Bluetooth" | green | until something happens |
| Idle, app connected | the same, the phone filled | green | same |
| Pairing window (B) | Bluetooth rune + "HoopLoop Stick", the ID large, a line shrinking with the window seconds left | blue, 1 s blink | the 5-minute window |
| Code | lock + "HoopLoop Stick <ID>" (portrait: the ID), code 3+3, a 60 s line | blue | up to 60 s |
| Wrong code | lock + red cross | red, 2 blinks | 1.5 s, then back to the window |
| Connected | phone + green check | green, 2 blinks | 1.5 s |
| Receiving (disk away) | blue arrow + the file name (or a file icon + its extension), percent, bytes so far / size, progress line | yellow | the whole reception |
| Delete / move (disk away) | card + moving dots | yellow | while the operation runs |
| Card preparing (format) | card + the format written ("FAT32" / "FAT16") + moving dots | yellow, slow blink | while it runs |
| Done | green check | green, 1 blink | 1.2 s; new work cuts it |
| Failed / cut / cancelled | red cross in a ring | red, 2 blinks | 2 s; new work cuts it |
| No card | card crossed out | red | until a card is back (shown after 3 s without one) |
| Card unreadable / needs preparing | card + ?, "exFAT/NTFS" when that is what the card holds, its size | yellow, 1 s blink | until fixed |
| Card read-only | card + lock | yellow, 1 s blink | until the card is replaced (the mount's write probe failed, 5.9) |
| Wi-Fi connecting / failed | the network name + waves filling / waves + cross | blue blink / red, 2 blinks | until joined / 2 s |
| Wi-Fi joined | the network name + bars, waves + green check | green, 2 pulses | 1.5 s (raised on connecting -> online) |
| Identify | the ID in black on the accent blue, alternating every 0.5 s with the white ID on black | blue, 2 Hz | 3 s (the core's timer) |
| Refresh | circular arrow | green off once, then on | 1 s |
| Hold: pairing ring (around the Bluetooth rune) / red ring / let go | section 9.2 | blue / red blink / red | while held |
| Firmware error | warning triangle + a number | red, fast blink | until cleared (1 = USB start failed) |

Priority, highest first (one scene at a time): firmware error; the button (hold scenes, the let-go prompt of
`safe_restart`, the refresh notice); boot; identify; code; wrong code / connected notices; the disk away (receiving,
delete / move, preparing); done / failed notices; pairing window; Wi-Fi connecting / failed / joined; card problem; idle.
Identify covers the code for its own 3 s only; the code itself is shown only for the attempt the app started and is gone as soon as it has a result.
Nothing shows an IP, a folder, a password or the name of a phone. The Wi-Fi network name and the received file name
are shown only in ASCII the font holds. The 4-character ID is public. Portrait (80x160) draws the same scenes with
the same parts stacked (two-line name and ID, the byte line split at "/").

The LED has one owner and follows the table; the old blue flash when the machine reads the disk is gone (blue
meant four things).

### 9.4 Rotation, dimming

- Rotation 0..3 in quarter turns (0 and 2 landscape, 1 and 3 portrait), applied in the renderer, so the panel
  keeps one hardware orientation. A short press while the window or the code is shown turns it by one step; it is
  saved at once and survives power loss; a factory reset forgets it (back to 0).
- Backlight is PWM (LEDC, 4 kHz, active low). In the two idle scenes the stick dims to 20 % after 20 s without a
  scene change, event or press; any of those restores 100 %. Scenes that need an eye (card problems, work, errors)
  never dim. It is never fully off.
- Colours go to the panel high byte first (`lcd.c`, `LCD_SWAP_BYTES`); the panel's colour order is the factory one
  (BGR, inverted). Neither was checked on a real stick: the first flash must confirm red, green and blue.

## 10. Release before restart (stage 1, implemented)

`main/restart_gate.c` decides, `main/safe_restart.c` acts: while GPIO0 is low the LCD shows the let-go picture (full red ring + let-go icon, no words); the
restart happens only after the button has been up for 200 ms; a button that never comes up keeps the firmware
running (better than download mode). `test/host/test_restart_guard.py` fails the build if `esp_restart()` appears
anywhere else. Whether a software reset on the ESP32-S3 re-samples GPIO0 was not verified; the rule makes the
answer irrelevant.

## 11. Stages

Sizes are firmware days for one engineer, host tests included; the app side is separate.

| Stage | Status (2026-12-17, end of the build-all pass) | Built | Host-tested | Emulator | Needs hardware |
|---|---|---|---|---|---|
| 1 settings in NVS only | Done | yes, 0 warnings | yes | no (see `emulator.md`) | flash, restart rule |
| 2 ownership gate | Done | yes | yes (`test_disk_gate`, `test_session`) | no | detach/attach on the MC100E |
| 3 protocol core | Done: frame, xfer, listing, proto_cmd, store over fsops, stick ID; LCD receiving screen in `applink.c`. The temporary `POST /api/app` web route was dropped with the web (stage 7) | yes | yes (`test_proto_*`, 11 scripted journeys in `test_session`) | no | everything over a real link |
| 4 BLE | Done: NimBLE GATT, LCD passkey, bonds LRU 8, 2 connections, one sender, 2 s button window, IDENTIFY, Pair characteristic for iOS | yes | pairing/bond logic yes (`pairing.c`); GATT no | no | all of it |
| 5 card preparation | Done: `card_layout` (tested against `mkcard.py`), `card_prep` (raw writes, size confirmation, re-mount), FAT16 0x0E accepted, READ_TEST | yes | layout yes; device glue no | no | real cards, power cut mid-prepare |
| 6 Wi-Fi + USB setup | Done: Wi-Fi app carrier (STA only, off by default, key handshake, LAN only, mDNS). USB setup channel in the one build, on the bus only while the window is open (D7, 2026-12-18), compiles with 0 warnings | yes | no (transport glue) | no | all of it; composite USB on machines first |
| 7 remove web, WebDAV, setup AP | Done: app 1,505,920 B against 1,807,312 B with the web (stage 5 head), about 300 KB less even with the Wi-Fi link added; 13 web-only host tests removed with their code | yes | 22/22 | no | every app path again |
| 8 internal no-card disk | Removed and unsupported (review-5 Q3): it had no metadata journal, so a cut inside a rename could leave a name on freed clusters. The protocol's INFO disk kind 2 is never sent | no | – | no | – |

One firmware build: `idf.py build` (the `usbsetup` variant is gone, 2026-12-18). The wire spec is `protocol.md`.

Differences from the plan below, decided while building: READ_TEST counts a host read past the root folder's first
cluster at least 3 s after the start (version 2; it counted any read before, which the re-attach itself caused); stream transports carry plain frames (the header's `len` delimits them, no extra length prefix) and
SEND_CHUNK carries at most 1019 bytes; TEST.TXT is 36 bytes. (An earlier deviation kept the CDC interface always present, to avoid re-enumerating in front of
the machine; the owner overruled it on 2026-12-18 and D7 is back as designed: the stick already re-plugs after every
send, and the window replug uses the same path.)

### Stage 1: settings in NVS only (done on `app-link`)

Removed the card setup file, the card help file, the logs on the card and `/api/diag`; added release-before-restart.
Size: 0.5 day. Risk: an old card still carries `silbap-setup.txt` (may hold a Wi-Fi password in plain text); it is
now listed as an ordinary file so the user can delete it.
Owner checklist: (1) the firmware builds and flashes; (2) a web upload still appears on the machine after the
usual short blink; (3) nothing new appears on the card (no `silbap-help.txt`, no new `.silbap/*.log` lines);
(4) old `silbap-setup*.txt` / `silbap-help.txt` now show in the web list and can be deleted; (5) settings survive a
card swap; (6) BOOT 5 s no longer does anything (the web password is gone); (7) BOOT 15 s: at 15 s the LCD shows the
let-go picture (section 9.2) and nothing is erased while the button is held; releasing before 20 s resets and restarts normally (not a dark
screen), Wi-Fi forgotten, files kept; (8) the web help no longer mentions a setup file.

### Stage 2: ownership gate (makes today's web path safe, prepares the app path)

Content (done): `disk_gate` (pure + tests), eject/prevent-allow recording in `usb_msc.c`,
`refresh_exclusive_begin/end()`, generation counter, every web and WebDAV mutation through `fs_claim()`/`fs_release()`
(web: 409 `err.busy_machine` / `err.busy_disk` with a "다시 하기" button in the SPA, in all four languages; WebDAV:
503 + Retry-After), the web upload holding one detach from its first byte to its rename (D11), WebDAV MOVE/COPY as
one detach. Before stage 2 the web upload also wrote straight to the card (temp file, then rename) but with the
host attached the whole time (section 3.2). Size: 2 days. Risks: the machine's reaction to an unplug while it
is idle on its USB screen (already happens with today's replug); the 3 s window may be short for a machine that
writes in bursts (measure).
Owner checklist: in the stage-2 report (`stage2-report.md`), together with stage 1.

### Stage 3: protocol core (no partition change)

Content: `proto_frame`, `proto_cmd`, `xfer` (shared with the web upload), `listing`, `stick_id` (all host-tested
against the storage interface with a temp-dir backend like `test_fsops.c`), the LCD receiving screen, carried for
testing over a temporary `POST /api/app` web route that takes and returns frames. The partition table and the
settings stay (D11). Size: 3.5 days. Owner checklist: normal flash (settings kept); send, list, delete, move and
STAT via the test page; the receipt matches the file on the machine; pull the phone's Wi-Fi mid-send: the machine
gets the disk back within about 10 s and shows no partial file.

### Stage 4: BLE

Content: NimBLE GATT service, LE Secure Connections with passkey on the LCD, bond table with LRU, 2 connections,
writer lock, pairing window (no lockout since version 2), 2 s button, LCD screens, IDENTIFY. Size: 5 days. Risks: BLE throughput
(10-40 KB/s expected on iOS, unmeasured), BLE + Wi-Fi coexistence while the web still exists, RAM. Owner checklist:
pair an iPad and a phone (passkey from the LCD), a third device while both are bonded, send from each, try sending
from both at once (second sees busy), FORGET_ME, factory reset then reconnect (app shows the "forget in Bluetooth
settings" message), 9 devices -> oldest is evicted, measure a 500 KB send time.

### Stage 5: card preparation and the read test

Content: `card_layout` (classify, plan per profile, MBR builder; byte-equal test against `mkcard.py`), `card_prep`
through `refresh_exclusive`, widened accepted types and the size bound, READ_TEST (highest LBA read after the
prompt). Size: 3 + 1 days. Risk: erasing the wrong card; mitigated by the size confirmation, the explicit erase confirmation (the app asks twice) and the EXISTS answer with the counts.
Owner checklist: new exFAT card, factory FAT32 32 GB, an old 16 GiB layout (TOO_BIG), a 2 GB card, pull power
mid-prepare and prepare again; the machine reads both profiles; the read test says "read" on the MC100E.

### Stage 6: USB setup channel and Wi-Fi app transport

Content: composite MSC + CDC descriptor only during the window (re-enumerated in and out, D7), frames over CDC, Improv-style Wi-Fi provisioning,
APP_KEY_SET, TCP transport with the key handshake, Wi-Fi off by default. Size: 4 days. Risks: composite device on
old machines (the window opens at first boot with no bonds, i.e. possibly while in the machine), Windows/macOS
driverless CDC enumeration with MSC. Owner checklist: Windows laptop without Bluetooth: open the window, the app
finds the stick by cable, sets Wi-Fi, sends over Wi-Fi; the machine still reads the disk during and after the
window; plug a fresh stick (no bonds) into the machine: the machine still sees the disk while the setup channel is
present.

### Stage 7: remove the web, WebDAV and the setup AP

Content: delete the modules listed in section 4 "Goes"; 5 s button behaviour removed; NVS keys of the web removed.
Size: 1 day. Owner checklist: every app path from stages 3-6 once more; flash size and boot time noted.

### Stage 8: internal flash disk when no card is present (removed)

Built, then removed before beta (review-5 Q3): FAT16 on a wear-levelled partition had no metadata journal, so it was
not safe against power cuts. Attaching the journal to it (about 15 lines) is possible later, after WL safe-mode cut
tests.

## 12. Unverified without hardware

1. BLE throughput with the iPad mini 6 and a mid-range Android at MTU 185/247/517; the 10-40 KB/s figure is an
   estimate.
2. BLE + Wi-Fi coexistence on one radio (and with the setup AP while the web still exists); throughput and power
   draw on a weak machine port.
3. Whether the machine tolerates a composite MSC + CDC device for the minutes the window is open.
4. Windows 10/11 and macOS driverless binding of CDC-ACM beside MSC on this TinyUSB descriptor; Linux ModemManager
   probing the port.
5. Whether a software reset re-samples GPIO0 on the ESP32-S3 (made irrelevant by stage 1, still worth one check).
6. The 3 s host quiet window as a proxy for "the machine is not writing" on the MC100E; whether it sends START
   STOP UNIT or PREVENT/ALLOW at all.
7. Machine behaviour when the disk is detached while it shows its USB list.
8. NimBLE bond count and RAM with 8 bonds and 2 connections on the IDF version used; NVS size for the bonds.
9. Card write latency while receiving over BLE (16 KiB blocks), and how the machine reacts to losing the disk for
   the length of a BLE reception (seconds) instead of a 500 ms replug.
10. The 30-symbol ID alphabet's legibility at the LCD size; the 8 colours on the ST7735 panel.
11. Everything in the card preparation stage that depends on the card (counterfeit capacity, SDXC handling).
12. The firmware runs: all stages build with ESP-IDF v5.5.2 without warnings (the one build), but nothing was flashed.
13. Whether TinyUSB/the host tolerates our VBUS-off while a WRITE10 is queued: the gate's 3 s quiet window makes it
    unlikely but does not exclude it.
14. Version 2 additions that only a device can show: the store-full eviction path for a ninth bond
    (`ble_link.c` `store_status`), security re-established by the stick on reconnect, the Wi-Fi 2 s send timeout,
    card preparation detaching a broken volume, READ_TEST's LBA rule on the MC100E (does opening its USB list read
    past the root's first cluster?), the heap watermark with BLE and Wi-Fi up.
15. Review 2 additions: the file commit's power-cut safety rests on the card writing whole 512-byte sectors in order
    (a card whose controller tears or reorders writes on power loss is outside what the host sweep can show); the
    write probe's verdict on a locked microSD adapter (there is no write-protect pin on this board); the BLE slot
    rules with a real stranger and iOS's reconnect timing; the 12 s wait of a restart behind a slow card operation.

16. Review 3 additions: the stack high-water marks on the device (the gate's figures are a static worst case);
    whether the MC100E reacts to UNIT ATTENTION 06/28/00 and to the bus cycle after a card swap; torn-sector and
    reordering behaviour of the actual cards (see 5.9 "What the cut model covers"); the Wi-Fi accept policy's 1 s
    grace with a real stranger on the LAN.

### 12.1 Owner's hardware checklist (review 5, rewritten in review 6)

Only hardware can tell: how real cards tear (this decides how often the journal check refuses a genuine tear, 5.9);
whether busy and CMD13 ordering hold; the device stack and heap headroom; the MC100E with a hidden `.hooploop`, UNIT
ATTENTION and the VBUS gap; cheap cards that damage neighbouring sectors.

**What is on the table.** The stick (T-Dongle-S3, 16 MB flash); a USB cable or extender if the stick does not fit the
PC port (not documented: ask); a PC with ESP-IDF v5.5.2 or `esptool.py` (the VM has no USB, so flashing is done on the
PC; how to install it: not documented: ask); a microSD reader for the PC; the Janome MC100E; a phone to time things;
cards: the fullest one you have, a new exFAT card (64 GB or more), an old FAT card of 2 GB or less holding designs, a
Windows-formatted FAT32 card holding designs, and two other brands, one of them a cheap no-name card (which sizes the
machine accepts beyond these: not documented: ask). Before step 1, write down the names and sizes of the designs on
each card, and keep a copy of each design on the PC.

**What sends files.** Steps 3, 4, 5, 8, 9 and 10 need something that sends a design to the stick: the HoopLoop Stitch
app over Bluetooth or Wi-Fi (whether it already has the stick link: not documented in this repo: ask). The USB cable
does not carry files or the card commands any more (owner, 2026-12-18): it only hands over the Wi-Fi details
(`HELLO`, `INFO`, `APP_KEY_SET`, `WIFI_SET`, `WIFI_ENABLE`; everything else answers `WRONG_LINK`), so the repo's CLI
`tools/applink-cli/applink_cli.py --serial PORT` can do `hello` and the setup commands only. Step 7 (format) is done from
the app over Bluetooth, and once over Wi-Fi. Steps 7, 11 and 12 need the app; if the app cannot do them yet, leave them
out.

**Builds.** Default: `idf.py build` (steps 1 to 10 on the machine). The CLI uses the same build: press the button 2 s (or boot a stick with no bonds) and the serial port appears, until the window closes. Dev: the same with `sdkconfig.defaults.dev` and `build-dev` (a serial
log port, step 11 only; it cannot carry the CLI). Do not put the dev build in the MC100E (its serial port is always
there); the default build shows a serial port only while the window is open, and step 13 is the test of that.

**What is a pass and what is a failure.** The LCD has no words, so each step names a picture (section 9.3). A step
fails when, afterwards, any of these is true: a design is missing or does not open (on the machine, or copied to the
PC); a design has the wrong size or content (compare with your copy: same size, and the same `shasum -a 256` on macOS
or Linux, `certutil -hashfile FILE SHA256` on Windows); the machine or the PC cannot read the card (it asks to format
it, or shows no files). Do not rely on the boot log: the card is mounted before USB starts, so the boot-time lines are
lost. Judge by the LCD, the LED, the machine and the PC. A pulled stick may leave lost clusters (chkdsk or fsck may print
"lost clusters", "lost chains" or "lost allocation units"): that is not a failure. If chkdsk (Windows, without `/f`),
`fsck_msdos -n /dev/diskNs1` (macOS) or `fsck.fat -n` (Linux) names a cross-linked file or a damaged folder, count it as
wrong content and write the line down.

**Checking a card on the PC** (used below): take the card out of the stick, put it in the PC's reader, open EMB/Embf,
compare the list of names and sizes with yours, copy two designs to the PC and compare them with your copies; then put
the card back in the stick. This is the only PC check required.

#### First flash

1. Build the default firmware (`idf.py build`, ESP-IDF v5.5.2; `partitions.csv`: one factory app at 0x20000, 16 MB flash).
2. Copy `build/flash_args`, `build/bootloader/bootloader.bin`, `build/partition_table/partition-table.bin` and
   `build/SilbapRemoteStick.bin` to the PC, keeping that folder layout. Take the card out of the stick (flashing does
   not write to the card, see below; taking it out removes any doubt).
3. Enter download mode: pull the stick, hold its button (the BOOT button, GPIO0, the only one), plug the stick into the
   PC (which port: not documented, any PC port that fits), then let go. The LCD stays dark (`restart_gate.h`). Which
   serial port the PC then shows: not documented: ask; leave `-p` out and esptool looks for it itself.
4. From the folder of step 2: `esptool.py --chip esp32s3 write_flash @flash_args` (the file holds `--flash_mode dio
   --flash_freq 80m --flash_size 16MB` and the three addresses 0x0, 0x8000, 0x20000). To start with empty settings run
   `esptool.py --chip esp32s3 erase_flash` first: that wipes the bonds, the name, the rotation and the Wi-Fi settings,
   not the stick ID (derived from the chip's MAC, 6.1).
5. Pull the stick and plug it in again, without the button. Booted means: the LCD shows the logo with three dots (LED
   yellow) for about 1 to 3 s, then the 4-character ID in one colour (LED green). If the LCD stays dark you are still in
   download mode: pull the stick and plug it in without touching the button.
6. Colours (9.4: the colour order was never checked on a panel): hold the button for about 1.5 s: a blue ring; hold it
   for about 10 s (let go before 15 s: letting go cancels): a red ring. Pass: blue looks blue, red looks red, the ID is
   readable. Fail: blue and red swapped, or a negative picture: stop and report.

#### If a flash goes wrong

Download mode is the chip's own ROM mode and is not ours (D7), so it does not depend on what is in flash: pull the
stick, hold the button, plug it in, let go, and run step 4 again. A stick that shows nothing, restarts again and again
or shows the red warning triangle with `01` is handled the same way (for `01` first try a plain unplug and replug, 7.1).
The card is not touched by flashing: the image holds only the bootloader, the partition table and the app, written into
the stick's own flash, and the card sits behind a separate bus.

#### The steps

Put a card in the stick before each step; use the default build unless a step says otherwise.

1. **Boot on your fullest card.** Do: plug the stick into a USB power source and time it with a phone. Pass: the logo,
   then the 4-character ID within 10 s. Fail: no ID after 10 s, the card with `?`, or the triangle with a number.
2. **Machine listing.** Do: plug the stick into the MC100E and open its USB list. Pass: EMB/Embf and all designs are
   listed; no `.hooploop` and no `~HL` file. Fail: a design missing, an extra `.hooploop` or `~HL` file, or the machine
   cannot read the disk.
3. **20 sends** (10 over Wi-Fi and 10 over BLE with the app): new, replace, and the same
   name again. Time one 300 KB send with a phone and write it down (no limit is documented). Pass: the LCD shows the
   card with an arrow and a percent, then a check; every design opens on the machine; a replaced design shows the new
   stitches; the same name gives the numbered copy. Fail: a cross in a ring, a design that does not open, or the wrong
   stitches.
4. **30 pulls mid-send.** Do: start a send; while the percent bar shows, pull the stick out of its USB port (not the
   card); plug it back in; repeat. Every 10th time check the card on the PC. Pass: the LCD shows the logo, then the ID,
   never the card with `?`; the machine lists the old or the new design, never neither, and no `~HL` file; the PC check
   passes. Fail: a missing or damaged design, a `~HL` file, the card with `?`.
5. **Pull, then PC, then stick, 10 times.** Do: pull the stick mid-send; take the card out; on the PC rename one design
   and save one new design in the same folder; eject the card; put it back in the stick; plug the stick into the machine
   or a power source; then take the card out again and check it on the PC. Pass: both PC changes are there and the PC
   check passes. Fail: a PC change gone, a design missing or damaged, the card unreadable. (No one can time a pull into
   the 2-3 % window that leaves a journal header, so judge by the end state.)
6. **Plug-in power cuts.** Do: plug the stick in and pull it out of its USB port within about 1 s, 20 times, with an
   empty card and with a full one. Pass: EMB/Embf exist on the empty card; the PC check passes; all designs open. Fail:
   EMB/Embf missing, a design missing or damaged, the card unreadable.
7. **Card preparation** (needs the app). Pass and fail are the same for each case: after a refusal the card is unchanged
   on the PC; after a preparation the machine lists EMB/Embf.
   - (a) A card with one design: the app says it holds files (with their number), asks twice; on cancel at either
     dialog the card is unchanged on the PC; after the second OK the card is prepared and the design is gone. The LCD
     never shows the card with the warning triangle before the second OK.
   - (b) An old FAT card with designs (2 GB, or one formatted by a machine): the same, and then again choosing the
     old-machine profile.
   - (c) A new exFAT card: the card with a triangle and moving dots, then the ID; the machine lists EMB/Embf; the read
     test says "read".
   - (d) Pull the stick out of its USB port during (c), then prepare again: it succeeds.
   - (e) A new exFAT card that you formatted and opened on a Windows PC (it may now hold a hidden `System Volume
     Information` folder and nothing else): prepared like (c). A card opened on a Mac (dot folders): not documented
     whether it is prepared; write down what the app says.
   - (f) A Windows-formatted FAT32 card with designs: as (a).
   - (g) A card the stick cannot read (NTFS, or GPT with data): the app says the contents are unknown, asks twice, then
     prepares it. The button never prepares anything: press it on a card with files and check nothing changed.
   Fail: a card with files is prepared without the second OK, or a card with nothing is refused.
8. **Card swap within 2 s.** Do: with the stick powered, take out the card and put another one in within 2 s, once idle
   and once mid-send. Pass: the LCD shows the card crossed out, then the ID (mid-send: a cross in a ring); the second
   card's designs are untouched; both cards read on the PC; the interrupted design on the first card is absent or
   complete. Fail: a design on the second card changed, a card unreadable, a half design.
9. **Full card.** Do: send a design larger than the free space. Pass: a cross in a ring; the app says there is no room;
   nothing else changed on the card. Fail: any design changed or the card unreadable.
10. **Repeat step 4 with the two other card brands**, one of them a cheap no-name card (10 pulls each). Pass and fail as
    in step 4.
11. **Heap** (needs the app and the dev build). Do: flash the dev build; open a terminal program on its serial port, 115200,
    one that reconnects when the port comes back (the port disappears whenever the stick's USB is cut; for example
    `tio`; the repo names none); connect over BLE and over Wi-Fi and run a send; read the line `heap free N, lowest M`
    (printed once a minute). Pass: M is above 20 KB (the review's proposed floor; not measured yet). Fail: below 20 KB:
    report it (`MJ_CAP` 24 to 16 in `main/mjournal.h` frees 8 KiB). The stack lines on this build read `stack: <task> ...:
    N B never used`: pass when TinyUSB and wifilink show 2458 B or more and applink 3277 B or more.
12. **A stranger on Wi-Fi** (needs the app with Wi-Fi set up). Do: on a PC on the same network run `nc stick-ID.local 7301`
    (ID in lower case, as in `tools/applink-cli/README.md`) and leave it open; then connect the app. Pass: the app
    connects within 2 s. Fail: it takes longer or does not connect.
13. **The machine after the window** (D7, 2026-12-18). Do: with the stick in the MC100E, press the button 2 s; after a few
    seconds the machine sees the stick re-enumerate, now with a serial port. Close the window with a short press;
    repeat and let the 5 minutes run out; once more press 2 s while the machine is writing a design. Then open the USB
    list on the machine. Pass: after the window closed the machine reads the card again and shows EMB/Embf and every
    design; while it was open the machine did not hang or restart; a write in progress finished intact and the
    re-enumeration came 3 s after it. Fail: the machine cannot read the card after the window, a design is broken, the
    machine hangs or restarts (then open-risk item 3 holds). On a Windows PC the same: the port appears without a driver
    while the window is open, disappears when it closes, the disk stays openable.

If a step cannot be done because the app lacks the function, write "not done: app" and go on. A step that was not done
is not a pass.

## 13. Review fixes (protocol version 2, 2026-12-17)

What changed after the first review, by area. The finding-by-finding list with commits and tests is in the fix
report; the wire changes are in `protocol.md` section 9.

| Area | Change |
|---|---|
| Disk | Raw card access refuses a mounted card unless it unmounts first; space queries hold the card lock; card preparation detaches whenever a card is in the slot; LIST holds off the coherency re-mount while its directory is open |
| Receiving | The name is made FAT-safe before the EXISTS check; `EMB/Embf` is created on demand inside the detach; the file is closed, read back and CRC-checked before the rename; the receipt says folder, stored name, asked name, whether and why it changed, size, CRC; only new bytes keep a transfer alive |
| Pairing | No lockout; a fresh code per attempt; LRU eviction only after success; SC only, MITM required; the stick starts encryption for known peers |
| Links | Link events carry a generation so a late event from an old connection cannot touch a new one; FORGET_ME runs after its response is sent; BLE chunks respect the 512-byte attribute limit; unencrypted frames over 96 bytes are dropped |
| Wi-Fi | Key, Wi-Fi password, pairing and forget-all are refused (`WRONG_LINK`); card preparation is allowed on an authenticated session (tag, counter, session key); 2 s send timeout; smaller buffers; frames are authenticated, not encrypted (`protocol.md` 3.2 says what that exposes and why there is no AEAD) |
| Card errors | A write-protected card answers `READ_ONLY`; DELETE and MOVE give a code per item; MOVE never overwrites |
| READ_TEST | Counts only reads past the root's first cluster, 3 s after the start |
| Settings | The old web build's NVS keys (a plain-text Wi-Fi password among them) are erased at boot |
| Names | BLE name `HoopLoop Stick XXXX`; stick folder `.hooploop` |
| Tests | 25 host tests in ctest (one skipped without dosfstools/mtools): an end-to-end harness over the OS-free core (`test_applink`), a stdin/stdout host binary (`applink_host`) and the Python CLI's loopback tests (`tools/applink-cli`) |

## 14. Review 2 fixes (2026-12-17, same protocol version)

| Area | Change |
|---|---|
| File commit | Temp in the target folder, same-folder renames, the old file parked and deleted last, records and a mount-time recovery; the folder is grown before a send, never during one (5.9). Swept on ESP-IDF's FatFs at every sector write (`test_fcommit`) |
| Conflicts | "Do not replace" is checked after the detach and again at the commit |
| Disk | A failed re-mount presents no medium; the read gate counts the machine's reads; the raw card is classified on the refresh task; a write probe at mount answers `READ_ONLY` |
| Paths | The stick's folder is refused by its 8.3 alias; `~HL` names are refused and never listed |
| BLE | Unauthenticated links close after 60 s, authenticated idle ones after 60 s; one unauthenticated link at a time; frames joined with resync; answers never cross to a later connection on the same slot |
| Links | Restarts end every link first; control events never block a transport task; FORGET_ALL de-authenticates live links; a card error on the data channel is reported by SEND_STATUS/COMMIT |
| Bonds | The USB bond is replaced in place and never evicted |
| Wi-Fi | The stack starts only when Wi-Fi is first switched on; no DHCP address in 30 s reconnects; the handshake and tags are a pure module (`wifi_session.c`, `test_wifi_session`) |
| LCD | The scene model from the LCD branch; done / failed / connected / wrong code / Wi-Fi failed / read-only come from real outcomes |
| Card format | Checked in-repo by `test_card_format` (fatcheck + FatFs), dosfstools no longer needed |
| Flash wear | The bond table is written to NVS when the LRU order changes, not on every reconnect |
| Secrets at rest | Wi-Fi password and app keys are in NVS without flash encryption: someone holding the stick can read them out with a cable. Accepted for a hobby device whose worst case is sending files to the card; turning on NVS encryption needs flash encryption and a key partition (a later decision) |
