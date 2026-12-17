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
- Automatic choice of the "old machine" card format. It is offered only after a failed machine-read test.
- Changing how the refresh/replug works. It works on the owner's Janome MC100E and is reused as is.

## 2. Decisions (binding, from the owner)

| # | Decision |
|---|---|
| D1 | DIY hardware (users buy the dongle and card). No OTA. |
| D2 | Settings live only in on-board NVS. The card holds designs only: no setup file, help file or logs on it. |
| D3 | The firmware prepares cards (no `tools/mkcard.py` for users). Default exposed disk FAT32, 4 GiB, 4 KiB clusters. "Old machine" profile FAT16, 1.9 GiB, 32 KiB clusters, offered only after a failed machine-read test. The rest of a large card is left unused. Later: with no card, internal flash is a small FAT16 disk; a prepared card takes priority. |
| D4 | Web pages, WebDAV and the setup access point go away at the end. Wi-Fi is then used only by the app, with the same commands as Bluetooth, off by default, answering only a paired device's key, local network only. BLE comes first. Until the app path is complete the existing web upload keeps working. |
| D5 | Pairing (페어링): a 6-digit connection code (연결 코드) shown on the LCD, new and random for every attempt; no lockout; a failed or cancelled attempt changes nothing; the least recently used BLE bond is evicted only after a ninth device's pairing succeeded; Just Works and legacy pairing refused (owner, 2026-12-17). Stick ID of 4 characters from a 30-symbol alphabet plus a colour derived from it, on the LCD and in the app. Up to 8 bonds (least recently used evicted), 2 connections, 1 writer; a second device gets BUSY. |
| D6 | A PC without Bluetooth is set up over the USB cable: a setup channel beside mass storage, modelled on Improv Wi-Fi serial provisioning. |
| D7 | Button (GPIO0, the only one): short press = re-present the disk (exists). 2 s = "연결 받기" for 5 minutes: BLE pairing and the USB setup channel open together (the stick re-enumerates as mass storage + setup channel for that window only; a stick with no bonds starts in this state). 15 s shows "release to reset" and the factory reset runs when the button is RELEASED in [15 s, 20 s) (release at 20 s or later cancels; section 9). Hold-while-plugging is ROM download mode and is not ours. Every firmware-initiated restart first shows a release prompt and waits for the release. |
| D8 | Factory reset wipes Wi-Fi settings, bonds and the user-given name. It keeps the stick ID, the card's files and the card format. |
| D9 | Placement is decided by the app per format: Janome JEF goes to exactly `EMB/Embf/`, everything else to the root. The folder is pre-created. "Sent" only on the stick's receipt. No auto re-upload; a read-only "다시 확인" receipt query. A test transfer at first connection. File list (paged, 16 entries, opaque cursor, disk generation number), delete (one, or a batch of up to 32 paths with one detach/re-attach) and move between folders, for all files whoever put them there. |
| D10 | One owner of the disk: a wireless write/delete detaches from USB, writes, re-attaches, using the existing refresh/replug code. If the host wrote within the quiet window the stick refuses with BUSY and the app offers a manual retry. The host's eject (START STOP UNIT, PREVENT/ALLOW MEDIUM REMOVAL) counts as "host let go". |
| D11 | No staging area (2026-12-17). A received file is written straight to the card while the disk is detached from the machine for the whole reception (section 5.8). The partition table stays as it is unless a later stage needs a change for its own reason. |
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
- USB: MSC only (`CONFIG_TINYUSB_CDC_ENABLED=n` in `sdkconfig.defaults`); a dev build may add a CDC console.
- PSRAM: none is configured in `sdkconfig.defaults`; whether the board has it is not checked here. The design does
  not rely on PSRAM.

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
| `main/usb_msc.c` | Record host eject (START STOP UNIT LoEj=1/Start=0) and PREVENT/ALLOW state; expose `usb_msc_host_released()`; a composite descriptor (MSC + CDC) for the setup window | 2, 6 |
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
| 0x03 | IDENTIFY | window | – | – (LCD shows full-screen colour + ID, LED blinks in the colour, 3 s) |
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
| 0x41 | CARD_PREPARE | bonded | profile (u8: 0 default FAT32 4 GiB, 1 old machine FAT16 1.9 GiB), confirm (u32 = card size in MiB as the app showed it) | phase notifications, then state |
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
| 7 | WRONG_LINK | Not allowed on this link (key, Wi-Fi password, pairing, forget-all and card preparation on Wi-Fi) |
| 10 | BUSY_MACHINE | The machine wrote within the quiet window (3 s) and has not ejected. App shows a manual "다시" (never automatic) |
| 11 | BUSY_OTHER_DEVICE | Another device holds the writer lock; body carries its platform word |
| 12 | BUSY_STICK | The stick itself is busy (card preparation, remount, replug) |
| 20 | NO_CARD | No card and no internal disk |
| 21 | CARD_NEEDS_PREP | A card is present but not prepared (state in 5.6) |
| 22 | CARD_ERROR | Card I/O failed |
| 23 | NO_SPACE | Not enough free space: checked at SEND_BEGIN (size + 1 MiB headroom, `FS_HEADROOM`, before anything is written); a write that still runs out aborts the transfer |
| 24 | – | Reserved (was TOO_LARGE for a staging area; D11 removed it. The only size limit is the card's free space) |
| 30 | BAD_PATH | Path syntax, length, hidden name, or folder outside the rules |
| 31 | NOT_FOUND | |
| 32 | EXISTS | Target exists and on-conflict = fail |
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
- USB setup channel and Wi-Fi: the same frames with a length prefix on a byte stream (CDC-ACM; TCP). File data
  uses SEND_CHUNK as a frame op (0x25, body = xfer id + offset + bytes, up to 1019 bytes) because those transports
  have no separate characteristic. Same acks. As built, frames go on the stream as they are (no length prefix).

### 5.6 Card states (stage 5; until then only 0, 1, 7)

0 NO_CARD, 1 OK, 2 UNREADABLE, 3 EXFAT_OR_NTFS, 4 FAT_NO_TABLE, 5 OTHER_TABLE, 6 TOO_BIG (accepted type, larger
than the profile), 7 FS_BROKEN. Everything except OK maps to `CARD_NEEDS_PREP` or `CARD_ERROR` for file commands.

### 5.7 Transports

| Transport | When | Carries | Authentication |
|---|---|---|---|
| BLE GATT | Always on (advertising), stage 4 | Command, response (notify), data characteristics in one 128-bit service; an open INFO-style read is HELLO only | LE Secure Connections, passkey shown on the LCD, IO capability DisplayOnly (MITM protection). Command/data characteristics require an encrypted, authenticated link |
| USB setup channel | Only during the "연결 받기" window, stage 6 | CDC-ACM interface beside MSC (driverless on Windows 10+, macOS, Linux), frames with a length prefix | The window itself (physical access: the button or a stick with no bonds). Pairing over USB stores an app key (APP_KEY_SET) instead of a BLE bond |
| Wi-Fi | Off by default; only after WIFI_ENABLE from a bonded device, stage 6 | TCP on the local network, frames with a length prefix, mDNS name `stick-<id>` | Session handshake with a paired device's app key: app sends device id + nonce, stick sends nonce, both prove the key with HMAC-SHA-256; frames then carry a truncated HMAC (or AES-CCM if the review prefers). Connections from non-local addresses are refused |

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

### 5.9 File commit and directory changes (review-2 M1-M3, review-3 M2, M3, I1, I4-I6; `main/fcommit.c`, `main/fsio_ff.c`)

The rule: after a power cut at any sector write, the next mount leaves every design intact under exactly one name
(for a replace: the old one or the new one, never neither, never a torn one), no two directory entries share a
cluster chain, no folder holds garbage entries, and nothing the stick made stays visible. Checked on the real FatFs
(ESP-IDF's `ff.c`, this project's `ffconf`) on a RAM disk that cuts the power after the n-th sector write, for every
n, then mounts, runs the recovery, checks with an independent FAT checker (`fatcheck.c`: chains, cross-links, sizes
against chains, both FAT copies, no garbage entries), and then cuts the recovery itself at each of its writes and
checks again (a second cut inside recovery: it must be idempotent):

| Test | Operations swept at every sector write (FAT16 2 KiB clusters, FAT32 512 B clusters) |
|---|---|
| `test_fcommit` | send, replace with larger / smaller / 0-byte, 0-byte over 0-byte, abort; folders with free slots and folders whose last cluster is full; long and 8.3 names; data area pre-filled with old directory entries (~8.6k cut runs) |
| `test_dirops` | rename in a folder, case-only rename, move to another folder, move into a folder whose last cluster is full (long and 8.3 names), folder move (its ".." rewritten), folder move to the root, mkdir, mkdir into a full folder, delete file, delete empty folder (499 cut runs + every recovery write cut again); a single failed write at every position of a replace and a move (transient error, not a cut), with the host given the card back before and after `fc_settle`; a card changed in a PC between a cut and the next mount (the received temp survives); a send's folder named by its 8.3 alias is in use; a folder moved into itself or below itself, also by an alias, is refused (`FS_EINTO_SELF`, nothing written); `.hooploop` hidden after every recovery |
| `test_review3` | the reviewer's five proofs P1-P5 (stale records, cross-folder move, full destination, reserved-name aliases, stack) |
| `test_mjournal` | the metadata journal alone: a group cut and torn (half, 0xFF, 0x00) at every write and its replay cut again; order against data writes; a failed replay finished before a host write |

**Names the stick creates.** All are 8.3 names without a long-name entry, starting with `~HL`. They are refused as
app paths in any case and with trailing dots or spaces (`~hl0001a.new. ` is the same entry to FAT; review-3 I6),
never listed, and never removed or moved by a delete or move of their folder's contents:

| Name | Where | What | Attributes |
|---|---|---|---|
| `~HLxxxxx.NEW` | target folder | the file being received (x = hex id) | hidden until the commit |
| `~HLxxxxx.OLD` | target folder | the old file during a replace, for a few sector writes | as the old file |
| `~HLxxxxx.MOV` | source folder | a case-only rename's intermediate name | as the object |
| `~HLGxxxx.TMP` | | the earlier design's grow placeholders: nothing makes them now; still reserved | |
| `RECV.JNL`, `COMMIT.JNL`, `MOVE.JNL` | `.hooploop` | the records R, C, M | |
| `GROW.JNL` | `.hooploop` | the earlier design's record G: dropped unread by the recovery | |
| `WPROBE.JNL` | `.hooploop` | the mount's write probe (I9), removed at once | hidden |
| `.hooploop` | root | the stick's folder | hidden: set when the stick makes it, and again by every recovery (a machine may clear it) |

Where work files live (review-3 I1): always in the folder they are about, as `~HL` 8.3 names, and they are always
gone before the host gets the card: at the end of the operation, or by the recovery that runs at mount (before USB
is started) and in `fc_settle()`, which every exclusive section runs before it gives the card back (review-3 I4). A
`~HL…OLD` cannot be left visible by a cut: the sweeps assert that no `~HL` entry exists after recovery, also for a
0-byte replace (which the earlier design could not tell apart, because empty files share cluster 0). The one way
one stays is a card that refuses the recovery's writes; then the record stays too, and every later mount and every
operation tries again first.

**Records (format HLJ2).** One small file per kind, written once as a new file and closed (FatFs `f_close` =
`f_sync`: data, FAT, entry) before the step it guards, never rewritten in place:

| Bytes | Field |
|---|---|
| 4 | `"HLJ2"` |
| 1 | kind: `R`, `C` or `M` |
| 4 | id (the `xxxxx` of the work names) |
| 2 + n, four times | dir, name, dir2, name2 (u16 length, bytes; unused fields empty) |
| 13 | identity a: first cluster u32, size u32, stamp u32 (FAT date << 16 \| time), flags u8 (folder, case-only) |
| 13 | identity b, same layout |
| 4 | CRC-32 of everything before it |

Identities (review-3 M3): C carries a = the received file as it will be under the name and b = the old file under
the name (empty when none); M carries a = the object being moved. The recovery acts on an entry only when its first
cluster, size and stamp match the record. A record that does not match the card (a record that outlived its
operation, or a file the machine saved later under that name) never touches a user file: the record is removed and,
at most, the stick's own `~HL` temp of that id goes. A torn or short record fails its CRC and counts as absent,
which is right because the step it guards had not started. A failed record removal is never ignored: it is
remembered (`s_left`) and recovery runs again before the next operation and before the host gets the card.

**Errors after a record exists.** A FatFs call that returns an error may still have changed its sector window, and
the next FatFs call writes that window out (found by `test_dirops`' single-write failures: a "failed" rename landed
after the commit had removed its record, and the old design was left as `~HL…OLD` with the name empty). So once a
record is written, no error is taken at its word: the record stays and the recovery decides from the card.

**Room: no folder grows while an entry is added.** FatFs grows a folder by linking a new cluster into the chain and
only then zeroing it (`ff.c` `dir_next` -> `create_chain` -> `dir_clear`). A cut between the two leaves a folder
cluster of old bytes, which every FAT driver reads as entries pointing into other files (review-3 P3). So before ANY
operation adds an entry to a folder (a send's temp and final name, a move's destination, a new folder's parent, a
record in `.hooploop`), the folder must already hold, first-fit as FatFs allocates, every entry the operation and
its recovery may add. When it does not, `fsio_dir_extend` grows it the other way round: it zeroes a free cluster,
marks it end-of-chain in every FAT copy (first copy first), and only then links it to the folder's last cluster.
A cut at any of those writes leaves the old folder plus at most one lost cluster, or a longer folder whose new
cluster reads as free slots. No record is needed for that. A fixed FAT16 root never grows (answers "full").

**Send (SEND_BEGIN .. SEND_COMMIT).**

| # | Step | A cut after this step leaves | Recovery |
|---|---|---|---|
| 0 | Room in the folder for T, O, the name and the name back (grow pre-zeroed if needed) | maybe a longer folder | nothing to do |
| 1 | Write R (dir, id) | R | R without C: unlink T if present, drop R |
| 2 | Create T `~HLxxxxx.NEW` hidden | R, empty T | same |
| 3 | Write chunks, close T, read back, CRC | R, partial or complete T | same (the app got no receipt) |
| 4 | Stat the name N on the volume now (after detach + fresh mount); EXISTS for "do not replace" | | |
| 5 | Room again; T: date, clear hidden; stat T | R, T | same |
| 6 | Write C (dir, id, name, a = T, b = old N) | R, C, T, (old N) | back: old N kept, T unlinked |
| 7 | Replace only: rename N -> O `~HLxxxxx.OLD` | R, C, T, O, maybe a torn N entry on O's chain | torn entry forgotten (not unlinked); O renamed back to N; T unlinked |
| 8 | Rename T -> N | R, C, N on T's chain, maybe T still on the same chain, O | T forgotten (not unlinked); O unlinked |
| 9 | Replace only: unlink O | R, C, N, maybe lost clusters of O | nothing but C, R |
| 10 | Drop C, then R | nothing | |

**Recovery of C (`recover_commit`), by what is on the card** (T = `~HL<id>.NEW`, O = `~HL<id>.OLD`, N = the name;
"= a" means the entry matches identity a):

| T | O | N | Decision |
|---|---|---|---|
| exists, != a | any | any | stale record: nothing touched |
| any | exists, != b | any | stale record: nothing touched |
| = a | none or = b | none | back: O renamed to N if present, T unlinked |
| = a | none or = b | = b (O and N one file) | back: O entry forgotten, T unlinked |
| = a | any | = a (T and N one file) | forward: T entry forgotten, O unlinked (or forgotten if it is N) |
| = a | any | someone else's | T unlinked, O left where it is (a design) |
| none | = b | = a | forward: O unlinked |
| none | = b | none | not a cut state (N removed after the commit): O left alone, logged |
| none | none | any | done: records dropped |

Before deciding, any other entry of the folder that is the same object as T or O (a long-named entry torn by a cut
inside a rename: the 8.3 part survives on the same chain) is forgotten. "Forgotten" (`fsio_forget`) clears an entry
and its long-name parts and leaves the chain to the entry that stays; "unlinked" frees the chain and is only used on
an entry no other entry shares a chain with.

**Directory changes (MOVE, rename, mkdir, delete; review-3 M2).** Every change of an entry's name or folder goes
through one primitive, `fc_relink`, used by the app protocol and the web alike:

| # | Step | A cut after this step leaves | Recovery of M (`recover_move`) |
|---|---|---|---|
| 0 | Room in the destination folder for the new name (and V for a case-only change) | maybe a longer folder | |
| 1 | Write M (S = dir/name, D = dir2/name2, a = S's identity) | M, S | S only: nothing happened, M dropped |
| 2 | `f_rename` S -> D: D's entries written | M, S and D on one chain | S forgotten (never unlinked): the chain stays with D |
| 3 | (a folder moved to another parent) its ".." rewritten | M, D, S | S forgotten; ".." set to D's parent |
| 4 | S's entries removed | M, D | ".." checked again for a folder; M dropped |
| 5 | Drop M | nothing | |

A case-only rename (`a.txt` -> `A.txt`) cannot be told apart by name after a cut (FAT finds both spellings as one
entry), so it goes S -> V (`~HLxxxxx.MOV`) -> D, and recovery finishes it forward once V exists, telling the
spellings apart with `fsio_real_name`. Entries that do not match a are never touched. `fc_mkdir` gives the parent
room first; FatFs zeroes the new folder's cluster before its entry is written, so a cut leaves a lost cluster at
most. `fc_remove`: `f_unlink` removes the entry first and frees the chain second, so a cut leaves lost clusters at
most, never an entry on freed clusters. The folder a send is writing into, and every folder above it, cannot be
moved or deleted while the send is open: the protocol answers IN_USE (35; review-3 I5).

**Where `f_sync` happens.** On every `f_close` (records, T) and inside every `f_rename`/`f_unlink`/`f_mkdir`/
`f_chmod`/`f_utime` (`sync_fs`, then `disk_ioctl(CTRL_SYNC)`). `fsio_forget`, `fsio_set_dotdot` and
`fsio_dir_extend` write through FatFs's window (or around it, invalidating it) and sync the same way.

**Torn sectors: the metadata journal (`main/mjournal.c`).** The file-level design above is proved against a cut
between whole sector writes. A card that loses power inside a sector write can leave that sector half old and half
new, or all 0xFF or 0x00; a torn FAT or directory sector destroys entries no file-level recovery can bring back, and
a sector holds the entries and FAT links of other files too. Measured without the journal (`RD_NOJOURNAL=1
DIROPS_TORN=1 test_dirops`): of the 499 cut points of the operations, a half-torn sector broke the invariant at 1 (a
rename inside one folder: FatFs writes the new entry and the removal of the old one in the same sector, and the tear
kept neither), an all-0xFF sector at 55 and an all-0x00 sector at 55; counting the recovery's own writes torn as well,
5, 121 and 121 runs went bad.

So every single-sector write of FatFs (FAT, directory, FSINFO, boot sector: FatFs writes metadata only through its
one-sector window) goes through a redo journal between FatFs and the card. The writes of one FatFs operation are held
in RAM (a group of at most 24 sectors, served to reads from there) and committed at its CTRL_SYNC, when the group is
full, and before any multi-sector write (file data must not overtake the metadata issued before it):

| # | Commit step | A cut or tear here leaves | Next mount |
|---|---|---|---|
| 1 | the images to card sectors 1025.. (the gap before the partition, never seen by the host) | home sectors untouched, no valid header | nothing: the group never happened |
| 2 | header at card sector 1024: `"HLMJ"`, version, count, sequence, home LBAs, CRC-32 over header and images; sync | torn header: CRC fails | nothing |
| 3 | the images to their home sectors; sync | some home sectors new, one maybe torn | replay: all images written home again |
| 4 | the header cleared (one zeroed sector); sync | torn header: CRC fails | nothing (step 3 had finished) |

The replay runs in the diskio's `disk_initialize`, i.e. at every FatFs mount, before FatFs reads a sector, and is
itself idempotent (a cut inside it is replayed again). A replay whose writes fail is kept and finished before any
other write, including the host's raw writes over USB (`sdcard_write` commits or finishes the journal first), so no
replay can later undo a host write. The effect: each group is all-or-nothing and groups land in order, so a torn
metadata sector is never seen, and the whole-sector cut model the recovery is proved against holds on a card that
tears. With the journal the same sweep has 0 bad cut points in all three tear modes (`test_dirops` runs them on every
build, the recovery's own writes torn too), and `test_fcommit` runs whole under `RD_TEAR=half|ff|00`. The record
logic is still proved without the journal (`RD_NOJOURNAL=1` runs of `test_dirops` and `test_fcommit`), which is what
the internal-flash variant and a card whose partition starts below LBA 1049 get.

Cost: each FatFs operation writes its metadata twice plus two header writes; a 300 KB send adds about 40 sector
writes. RAM: 12.5 KiB static.

**What the model still does not cover, stated honestly.**

- *Multi-sector writes torn.* File data and FatFs zeroing a new folder's cluster are written directly. Both are
  written before anything points at them (the temp is unlinked if the send did not finish; the folder entry comes
  after the zeroing), so a tear there is a cut before that step.
- *Reordered writes.* The model assumes the card commits writes in the order issued across a completed busy wait
  (each sync is a CMD13 after the card left busy). Most cards keep that order; none promise it.
- *Neighbour corruption.* A cut during a flash-page program can damage other sectors of the same erase block (pages
  written earlier, possibly long ago). Not modelled; no FAT-level design can defend against it.
- *A card moved elsewhere between a cut and the next mount on the stick* and changed there can have a few metadata
  sectors rewritten by the replay; the window is the milliseconds of one commit.
- *The machine writing at the same time.* Excluded by the disk gate: the host is detached for every change (7.1).

**Conflict policy (M3).** "Do not replace" (onc 0) is decided at step 4, on the volume as it is after the drive was
detached and re-mounted, not only at SEND_BEGIN; a file the machine saved in between makes the commit answer EXISTS
and the received temp is removed (the machine's file is untouched). Numbering (onc 2) tries `name (k)` in the same
lock hold as the rename.

**Old leftovers.** An old firmware's `.hooploop/tmp/up-*` files are left alone on purpose: one may share its chain
with a user's file after a cut in the old cross-folder rename, and deleting it would free that file's clusters.

**Card faults and swaps.** A card whose writes fail is found by the write probe at mount and answers READ_ONLY to
every change (review-2 I9). A card pulled during a send: the writes fail, the send is aborted, and the drive is
presented as "no medium" until a card is mounted again (M4). A card swapped without unplugging the stick (review-3
I2): the board has no card-detect pin, so the refresh task polls every 2 s; a re-inserted card is in idle state and
answers no CMD13 for the old address, so two failed polls end the old volume (a different boot-sector serial ends it
too). Until then no host READ10/WRITE10 can reach the new card (it is not initialised). When the new card is
served, the first host command gets UNIT ATTENTION 06/28/00 ("medium may have changed") and the bus is cycled as for
a refresh; the old card's FatFs objects fail validation, its open upload is forgotten by the new card's recovery,
and every listing cursor ends (generation).

**Stack (review-3 M1).** Everything in `fcommit.c` and `fsio_ff.c` runs under the SD lock, one call at a time, with
no recursion; paths, records and FatFs scratch (`FILINFO`, directory objects) are static, one set per function.
`tools/stack_gate.py` reads the real ESP32-S3 build (`-fstack-usage -fcallgraph-info=su`, set in the top-level
`CMakeLists.txt`), takes frame sizes from the `.ci` files and libc frames from the ELF, resolves the indirect calls
of the storage paths (fsops hooks, the store table, FatFs diskio, the SD host table), and fails when a task's
deepest chain into storage, plus 512 B for the context frame, exceeds 60 % of its stack, or when a storage chain has
recursion, a dynamic frame or an unresolved indirect call. It runs as the host test `stack_gate` when `build/`
exists. Only objects the linker used are read (a library's unused copy of a callback must not lend its edges), and
an indirect-call target that is not in the build fails the gate. Last run: main 3648 B of 8192 (45 %), refresh 3616
B of 8192 (44 %), applink 4304 B of 8192 (53 %), wifilink 2608 B of 6144 (42 %), TinyUSB 3520 B of 6144 (57 %; it
runs READ10/WRITE10 on the card and was at 86 % of the default 4 KiB); the worst chains include the assert/abort
tail of the FreeRTOS port, which is conservative.
On the device, `stack_mark()` logs a task's stack high-water mark whenever it reaches a new low, at the end of boot
(main task, after the mount's recovery), after every mount-time recovery on a card insert (refresh task) and after
each app command (applink task) and after each host WRITE10 (TinyUSB task): `I (..) stack: applink after a command:
3312 B never used (lowest so far)`.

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
  as MSC only), after the current setup session ends.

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

The USB setup channel follows OPEN/PASSKEY = enumerated, CLOSED = not enumerated (with the session rule in
6.3).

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

## 9. Button, LCD and LED

The LCD has **no words** (owner, 2026-12-17): icons, the 4-character stick ID in the stick's colour, the 6-digit
connection code, numbers, a progress bar and m:ss. Every picture differs from every other one in shape, not only
in colour (`tools/lcd-preview` renders them all, also in greyscale, from the firmware's own drawing code, and
`test_lcd_render.c` fails if two scenes look alike without colour). Landscape 160x80 and portrait 80x160, each
turned both ways (rotation 0..3). The font holds only the space, the digits, ':', '?' and A-Z (1248 bytes).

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

### 9.2 Button (D7); the one place the timings are written: `button_policy.h`

| Held | What the LCD shows | What happens |
|---|---|---|
| short press (released in [50 ms, 1 s)) | pairing window or code on the glass: the picture turns 90 degrees and the rotation is saved (NVS key `rot`). Otherwise the refresh arrow for 1 s | otherwise: forced refresh of the disk |
| [1 s, 2 s) | blue ring filling | - |
| 2 s | window picture (m:ss) | the 5-minute pairing window opens, once per press |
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
| Idle | the ID in the stick's colour | green | until something happens |
| Idle, app connected | the same + a small phone | green | same |
| Pairing window | radio waves + m:ss left | blue, 1 s blink | the 5-minute window |
| Code | lock + code 3+3 + a 60 s line | blue | up to 60 s |
| Wrong code | lock + red cross | red, 2 blinks | 1.5 s, then back to the window |
| Connected | phone + green check | green, 2 blinks | 1.5 s |
| Receiving (disk away) | card + arrow + percent + bar | yellow | the whole reception |
| Delete / move (disk away) | card + moving dots | yellow | while the operation runs |
| Card preparing (format) | card + warning triangle + moving dots | yellow, slow blink | while it runs |
| Done | green check | green, 1 blink | 1.2 s; new work cuts it |
| Failed / cut / cancelled | red cross in a ring | red, 2 blinks | 2 s; new work cuts it |
| No card | card crossed out | red | until a card is back (shown after 3 s without one) |
| Card unreadable / needs preparing | card + ? | yellow, 1 s blink | until fixed |
| Card read-only | card + lock | yellow, 1 s blink | until the card is replaced (the mount's write probe failed, 5.9) |
| Wi-Fi connecting / failed | waves filling / waves + cross | blue blink / red, 2 blinks | until joined / 2 s |
| Identify | the ID on its colour, alternating every 0.5 s with the ID on black | the stick's colour, 2 Hz | 3 s (the core's timer) |
| Refresh | circular arrow | green off once, then on | 1 s |
| Hold: pairing ring / red ring / let go | section 9.2 | blue / red blink / red | while held |
| Firmware error | warning triangle + a number | red, fast blink | until cleared (1 = USB start failed) |

Priority, highest first (one scene at a time): firmware error; the button (hold scenes, the let-go prompt of
`safe_restart`, the refresh notice); boot; identify; code; wrong code / connected notices; the disk away (receiving,
delete / move, preparing); done / failed notices; pairing window; Wi-Fi connecting / failed; card problem; idle.
Identify covers the code for its own 3 s only; the code itself is shown only for the attempt the app started and is gone as soon as it has a result.
Nothing shows the Wi-Fi name, an IP, a folder, a file name or a device name. The 4-character ID is public.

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
| 6 Wi-Fi + USB setup | Done: Wi-Fi app carrier (STA only, off by default, key handshake, LAN only, mDNS). USB setup channel built behind `CONFIG_SILBAP_USB_SETUP` (default off: MSC only), compiles with 0 warnings | yes (both variants) | no (transport glue) | no | all of it; composite USB on machines first |
| 7 remove web, WebDAV, setup AP | Done: app 1,505,920 B against 1,807,312 B with the web (stage 5 head), about 300 KB less even with the Wi-Fi link added; 13 web-only host tests removed with their code | yes | 22/22 | no | every app path again |
| 8 internal no-card disk | Built behind `CONFIG_SILBAP_INTERNAL_DISK` (default off; `partitions_internal.csv`, `sdkconfig.defaults.internal`): FAT16 on wear levelling, a prepared card takes over. INFO disk kind 2 | yes (both variants) | protocol side yes | no | all of it |

Variants: default `idf.py build`; USB setup `-D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.defaults.usbsetup"`;
internal disk `-D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.defaults.internal"` (use a separate `-B` folder
and `-D SDKCONFIG=<folder>/sdkconfig` for each). The wire spec is `protocol.md`.

Differences from the plan below, decided while building: READ_TEST counts a host read past the root folder's first
cluster at least 3 s after the start (version 2; it counted any read before, which the re-attach itself caused); stream transports carry plain frames (the header's `len` delimits them, no extra length prefix) and
SEND_CHUNK carries at most 1019 bytes; the USB setup channel's CDC interface is always present when built in (the
protocol answers only inside the window) instead of being added and removed with the window, because re-enumerating
in front of the machine is the bigger risk; TEST.TXT is 36 bytes.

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
prompt). Size: 3 + 1 days. Risk: erasing the wrong card; mitigated by the size confirmation in CARD_PREPARE.
Owner checklist: new exFAT card, factory FAT32 32 GB, an old 16 GiB layout (TOO_BIG), a 2 GB card, pull power
mid-prepare and prepare again; the machine reads both profiles; the read test says "read" on the MC100E.

### Stage 6: USB setup channel and Wi-Fi app transport

Content: composite MSC + CDC descriptor only during the window, frames over CDC, Improv-style Wi-Fi provisioning,
APP_KEY_SET, TCP transport with the key handshake, Wi-Fi off by default. Size: 4 days. Risks: composite device on
old machines (the window opens at first boot with no bonds, i.e. possibly while in the machine), Windows/macOS
driverless CDC enumeration with MSC. Owner checklist: Windows laptop without Bluetooth: open the window, the app
finds the stick by cable, sets Wi-Fi, sends over Wi-Fi; the machine still reads the disk during and after the
window; plug a fresh stick (no bonds) into the machine: the machine still sees the disk while the setup channel is
present.

### Stage 7: remove the web, WebDAV and the setup AP

Content: delete the modules listed in section 4 "Goes"; 5 s button behaviour removed; NVS keys of the web removed.
Size: 1 day. Owner checklist: every app path from stages 3-6 once more; flash size and boot time noted.

### Stage 8 (later): internal flash disk when no card is present

As in the earlier design note (FAT16 on a wear-levelled partition, prepared card takes priority). Size: 3 days.

## 12. Unverified without hardware

1. BLE throughput with the iPad mini 6 and a mid-range Android at MTU 185/247/517; the 10-40 KB/s figure is an
   estimate.
2. BLE + Wi-Fi coexistence on one radio (and with the setup AP while the web still exists); throughput and power
   draw on a weak machine port.
3. Whether the MC100E (and older machines) accept a composite MSC + CDC device, and whether re-enumeration into and
   out of the window upsets them.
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
12. The firmware runs: all stages build with ESP-IDF v5.5.2 without warnings (default, USB setup and internal-disk
    variants), but nothing was flashed.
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

### 12.1 Owner's hardware checklist (review 3)

Serial log at 115200 (`idf.py monitor`, or any terminal on the USB-serial port of the dev build).

1. **Stack marks.** Boot with a card: look for `stack: main at the end of boot: N B never used` and `stack: main after
   recovery: …`. Send ten designs (one replace, one 0-byte file, one move into another folder): look for
   `stack: applink after a command: N B never used (lowest so far)`. Pass: every N >= 2048 (the gate predicts about
   3900 for applink, 4500 for main). Pull and re-insert the card: `stack: refresh after recovery: N` >= 2048. Copy
   a large folder to the stick from a PC: `stack: TinyUSB after a WRITE10: N` >= 2048.
7. **Metadata journal.** After any power cut, the log line `metadata journal: a group cut by power loss was written
   home` may appear once at the next boot; `metadata journal: replay failed` must never appear with a good card.
2. **Card swap without unplug.** With the stick plugged into a PC: open the drive, swap the card for another one,
   wait 6 s. Pass: the log shows `SD card removed`, `SD card inserted`, `replug (another card)`; the PC shows the new
   card's files (not the old card's) without unplugging; copy a file to it and check it on another reader. Repeat on
   the MC100E: its USB list must show the new card's designs.
3. **Power cut during a send.** Start a 300 KB send from the app, pull the stick out of the machine at 30 %, 90 % and
   at "saving" (three runs). Re-plug: the log shows `file commit` recovery lines and no error; on a PC the folder
   has the old design (or the new one, for the "saving" run), no `~HL` files (also with hidden files shown), and
   `chkdsk /f` (Windows) or `fsck.vfat -n` (Linux) reports no errors.
4. **Power cut during a replace and a move.** As 3, for a replace of an existing design and for a move of a folder
   into another folder (cut right after pressing move). Pass: as 3; the moved folder is in exactly one place and
   its files open.
5. **Card swap during a send.** Pull the card at 50 % of a send and put another in. Pass: the send fails in the app
   (no receipt); the new card has no `~HL` files; the old card, put back later, recovers on mount (log) and has no
   `~HL` files.
6. **Wi-Fi stranger.** With one PC running `nc <stick-ip> <port>` and holding the connection open, connect the app
   over Wi-Fi. Pass: the app connects within 2 s.

## 13. Review fixes (protocol version 2, 2026-12-17)

What changed after the first review, by area. The finding-by-finding list with commits and tests is in the fix
report; the wire changes are in `protocol.md` section 9.

| Area | Change |
|---|---|
| Disk | Raw card access refuses a mounted card unless it unmounts first; space queries hold the card lock; card preparation detaches whenever a card is in the slot; LIST holds off the coherency re-mount while its directory is open |
| Receiving | The name is made FAT-safe before the EXISTS check; `EMB/Embf` is created on demand inside the detach; the file is closed, read back and CRC-checked before the rename; the receipt says folder, stored name, asked name, whether and why it changed, size, CRC; only new bytes keep a transfer alive |
| Pairing | No lockout; a fresh code per attempt; LRU eviction only after success; SC only, MITM required; the stick starts encryption for known peers |
| Links | Link events carry a generation so a late event from an old connection cannot touch a new one; FORGET_ME runs after its response is sent; BLE chunks respect the 512-byte attribute limit; unencrypted frames over 96 bytes are dropped |
| Wi-Fi | Key, Wi-Fi password, pairing, forget-all and card preparation are refused (`WRONG_LINK`); 2 s send timeout; smaller buffers; frames are authenticated, not encrypted (`protocol.md` 3.2 says what that exposes and why there is no AEAD) |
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
