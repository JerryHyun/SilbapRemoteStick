# App link: wire protocol, version 1

This is everything the app needs to talk to a stick. It describes what the firmware on branch `app-link` does,
not what it might do later. Where it differs from `design.md`, this file is right; a mismatch with the code is a
bug in one of the two. Code: `main/proto_frame.*` (frame), `main/proto_cmd.*` (commands), `main/listing.c`,
`main/xfer.*` (transfers), `main/ble_link.c`, `main/wifi_link.c`, `main/usb_setup.c` (transports),
`main/applink.c` (pairing window, bonds, acks).

## 1. Conventions

- All integers are little-endian: u8, u16, u32, u64.
- A `str` is a u8 length followed by that many UTF-8 bytes. There is no NUL, and a NUL byte inside is
  `BAD_FRAME`. The longest string is 255 bytes; most fields have a lower limit, given below.
- A path is relative to the disk root and `/`-separated, 1 to 64 bytes. The root folder is `""`, allowed only
  where noted. These are all refused with `BAD_PATH`:
  - a leading or trailing `/`, or an empty segment;
  - a `.` or `..` segment, or any segment that starts with `.`;
  - a backslash or a control byte.

  Names starting with `.` belong to the stick (`.silbap/tmp`): they are never listed and cannot be addressed.
- CRC-32 is zlib's `crc32()`: reflected polynomial 0xEDB88320, init and final xor 0xFFFFFFFF.
- A FAT time is a u32 holding `FAT date << 16 | FAT time`, in the stick's local time. 0 means unknown.

## 2. Frame

```
offset size field
0      1    ver      1 (PROTO_VERSION)
1      1    op       request: the command; response: op | 0x80; notification: 0x7F
2      2    seq      request id chosen by the app, echoed in the response; 0 in notifications
4      1    status   0 in requests; the result code (section 5) in responses
5      1    flags    0 (bit0 is reserved for multi-frame responses, never set in version 1)
6      2    len      body length, at most 1024
8      len  body
```

Rules:

- Every request gets exactly one response frame with the same `seq`. Responses are always a single frame.
- A request with `op` ≥ 0x80, `op` = 0x7F, a nonzero `status`, unknown flag bits, or `len` > 1024 is answered
  `BAD_FRAME` with an empty body.
- A frame whose `ver` is not 1 is answered `VERSION` (section 4, HELLO).
- An error response has an empty body. There are two exceptions:
  - `VERSION` carries the stick's version (u8).
  - `XFER_INCOMPLETE` carries the contiguous byte count (u32).
- Notifications use op 0x7F and seq 0. The first body byte is the kind. Version 1 sends one kind:

  | Kind | Name | Body after the kind byte | When |
  |---|---|---|---|
  | 1 | SEND_ACK | xfer id (u8), contiguous bytes (u32) | Every 4096 new contiguous bytes, and when a chunk arrives after a gap (its offset is past the contiguous end). |

  Kinds 2 (PHASE), 3 (DISK_CHANGED) and 4 (PAIRING) are reserved. Ignore any kind you do not know.

## 3. Transports

All three transports carry the same frames.

### 3.1 BLE (always on)

**Service and characteristics**

| UUID | What | Properties |
|---|---|---|
| `6b5f0001-8a3c-4c1e-9d2b-5f7e3a1c0b00` | Service | primary |
| `6b5f0002-8a3c-4c1e-9d2b-5f7e3a1c0b00` | Command: request frames, app to stick | write (with response) |
| `6b5f0003-8a3c-4c1e-9d2b-5f7e3a1c0b00` | Response: response and notification frames, stick to app | notify |
| `6b5f0004-8a3c-4c1e-9d2b-5f7e3a1c0b00` | Data: file bytes during a send | write without response |
| `6b5f0005-8a3c-4c1e-9d2b-5f7e3a1c0b00` | Pair: returns the stick ID (4 ASCII bytes) | read, encrypted + authenticated only |

**Advertising**

- The advertising packet carries the general-discoverable flags and the complete 128-bit service UUID.
- The scan response carries:
  - the complete local name `HoopLoop Stick XXXX` (19 bytes; with the manufacturer data the scan response uses 28 of 31), where XXXX is the stick ID (section 6);
  - manufacturer data of 5 bytes: `FF FF` (company id 0xFFFF, the "no company" test id), protocol version (u8),
    flags (u8, bit0 = pairing window open), colour index (u8, 0..7).
- The stick takes at most 2 connections and keeps advertising while it has fewer than 2.

**Fragmentation**

- A request frame may be split over several Command writes of any size. The stick joins them by the header's
  `len`.
- A response or notification frame goes out as notifications of at most MTU-3 bytes. Join them by the header's
  `len`.
- Frames on one connection never interleave.
- The stick offers MTU 517. Negotiate the MTU before sending files: the data chunk size follows it.

**Security**

LE Secure Connections with passkey entry:

- The stick's IO capability is DisplayOnly, with MITM protection and bonding.
- The stick shows the 6-digit passkey on its LCD; the user types it on the phone or computer.

To pair, read the Pair characteristic:

- iOS starts pairing by itself when that read fails with Insufficient Authentication.
- Android may call `createBond()` first.

The stick refuses pairing outside the pairing window (section 6.2): it disconnects at the passkey step.

An encrypted link that is not an authenticated bond of this stick is dropped and the stick deletes the bond. This
covers Just Works pairing and bonds the stick has evicted.

When a phone has forgotten the stick but the stick still holds the old bond, re-pairing works only while the
window is open.

**Data writes**

Each Data write is `xfer id (u8), offset (u32), bytes`. Bytes per write: at most MTU-3-5. The SEND_BEGIN answer
gives this as `max chunk`.

A write is dropped silently in these cases:

- the link is not authenticated;
- the xfer id is not the live transfer;
- the stick's receive queue (20 KiB) is full.

That last case is the flow control. Keep at most `window` unacknowledged bytes in flight, and resend from the last
acknowledged offset when the acks stop (section 4.3).

### 3.2 Wi-Fi (off by default)

**When the stick listens**

- Wi-Fi runs only after a bonded device sends `WIFI_SET` and then `WIFI_ENABLE on`. Both settings survive a restart.
- The stick runs in station mode only.
- It listens on TCP port **7301** and announces mDNS host `stick-xxxx.local` (lower-case ID) with service
  `_hooploop._tcp`, TXT `id=XXXX`, `v=1`.
- It accepts only peers on its own subnet, and only while Wi-Fi is enabled. It serves one connection at a time.

**Handshake**

Timeout: 10 s per read.

```
app   -> stick  "HLW1" (4 bytes ASCII), nc (16 random bytes)
stick -> app    "HLW1", ns (16 random bytes)
app   -> stick  proof = HMAC-SHA-256(K, "client" || nc || ns)            32 bytes
stick -> app    HMAC-SHA-256(K, "stick" || ns || nc)                      32 bytes (app checks it)
session key S = HMAC-SHA-256(K, "session" || nc || ns)
```

- `K` is the 32-byte app key this device set with `APP_KEY_SET` over BLE or USB.
- The stick tries the key of every bond. If no key matches, it closes the connection without an answer.
- The ASCII labels are used without a terminator.

**After the handshake**

- Every frame in either direction is followed by a 16-byte tag:
  `tag = HMAC-SHA-256(S, dir || counter || frame)[0..16]`.
  - `dir` is one byte: `'A'` (0x41) for app to stick, `'S'` (0x53) for stick to app.
  - `counter` is a u64 that starts at 0 for each direction in each session and grows by 1 per frame.
- A bad tag closes the connection.
- The link is authenticated as the bond the key belongs to.
- File data travels as SEND_CHUNK frames (op 0x25).
- 60 s without a frame closes the connection.
- The tag proves integrity and origin; frames are not encrypted. Keep Wi-Fi to the home network. Names and design
  files are the only content.

### 3.3 USB setup channel (not in the default build)

- Built only with `CONFIG_SILBAP_USB_SETUP` (`sdkconfig.defaults.usbsetup`). The default firmware is mass
  storage only.
- When built, the stick also shows a CDC-ACM serial port. Frames travel on it as they are; the header's `len`
  delimits them.
- File data uses SEND_CHUNK.
- Every command is answered `PAIRING_CLOSED` unless the pairing window is open. Inside the window the link counts
  as authenticated: physical access is the proof.
- Use it to send `APP_KEY_SET`, which creates a bond of its own named "USB". After that, use Wi-Fi.
- Dropping DTR ends the link.

## 4. Commands

**Auth column**

- `open`: any link.
- `window`: an unauthenticated link while the pairing window is open. `PAIRING_CLOSED` otherwise.
- `bonded`: an authenticated link (an encrypted BLE bond, a Wi-Fi session, or the USB channel inside the window).
  `NOT_PAIRED` otherwise.

**Card gate.** Commands marked `card` first need a usable disk:

- `NO_CARD`: no card and no internal disk.
- `CARD_NEEDS_PREP`: card state 2..6.
- `CARD_ERROR`: card state 7.

**Response bodies** below are the bodies of OK responses.

| op | Name | Auth | Request body | Response body |
|---|---|---|---|---|
| 0x01 | HELLO | open | min version (u8), max version (u8), app caps (u32), platform word (str ≤32, e.g. "iPad"; never a person's name) | version (u8), stick caps (u32, bit0 = this document), firmware version (str), stick ID (str, 4), colour (u8), name (str ≤16), window open (u8) |
| 0x02 | INFO | bonded | – | disk kind (u8: 0 none, 1 card, 2 internal), card state (u8), total bytes (u64), free bytes (u64), generation (u32), bond count (u8), busy (u8: 1 = another device is sending), busy platform (str, empty in v1), Wi-Fi state (u8: 0 off, 1 connecting, 2 online) |
| 0x03 | IDENTIFY | window | – | – (3 s: LCD in the stick's colour with its ID, LED in the colour) |
| 0x04 | RENAME | bonded | name (str ≤16) | – |
| 0x05 | OPEN_PAIRING | bonded | – | seconds left (u16) |
| 0x06 | FORGET_ME | bonded | – | – (this device's bond is deleted after the response) |
| 0x07 | FORGET_ALL | bonded | – | – (all bonds deleted, window opened; files and name kept) |
| 0x10 | LIST | bonded, card | folder (path or ""), cursor (8 bytes, zeros = start), flags (u8, 0) | generation (u32), entries in folder (u32), next cursor (8 bytes, zeros = end), count (u8 ≤16), count × {name (str), size (u32), kind (u8: 0 file, 1 folder), FAT time (u32)} |
| 0x11 | STAT | bonded, card | path | exists (u8), size (u32), FAT time (u32), generation (u32). Read only: never detaches the disk |
| 0x12 | DELETE | bonded, card | count (u8, 1..32), count × path | generation (u32), free bytes (u64), count × result (u8) |
| 0x13 | MOVE | bonded, card | count (u8, 1..32), count × {from (path), to folder (path or "")} | generation (u32), count × result (u8) |
| 0x20 | SEND_BEGIN | bonded, card | path, size (u32), crc32 (u32), on conflict (u8: 0 fail with EXISTS, 1 replace, 2 add " (n)") | xfer id (u8), max chunk (u16), window (u16, 8192), resume offset (u32, always 0) |
| 0x21 | SEND_STATUS | bonded | xfer id (u8) | contiguous bytes (u32), state (u8: 1 receiving, 2 all bytes in) |
| 0x22 | SEND_COMMIT | bonded, card | xfer id (u8) | stored path (str), bytes (u32), crc32 (u32), generation (u32) |
| 0x23 | SEND_ABORT | bonded | xfer id (u8) | – |
| 0x24 | TEST_FILE | bonded, card | folder (path or "") | as SEND_COMMIT, for `TEST.TXT` (36 bytes, `HoopLoop Stitch: this stick works.\r\n`, replaced if present) |
| 0x25 | SEND_CHUNK | bonded, card | xfer id (u8), offset (u32), bytes (at most 1019) | contiguous bytes (u32). For Wi-Fi and USB; BLE uses the Data characteristic |
| 0x30 | WIFI_SET | bonded | SSID (str 1..32), password (str: empty for an open network, else 8..64) | – (never echoed anywhere) |
| 0x31 | WIFI_ENABLE | bonded | on (u8) | Wi-Fi state (u8) |
| 0x32 | APP_KEY_SET | bonded | key (32 random bytes) | – (stored with this link's bond; on USB a new bond "USB") |
| 0x40 | CARD_STATE | bonded | – | card state (u8), card bytes (u64), exposed bytes (u64), profile (u8) |
| 0x41 | CARD_PREPARE | bonded | profile (u8: 0 FAT32 ≤4 GiB, 1 FAT16 ≤1945 MiB), confirm (u32: card size in MiB, `card bytes >> 20` from CARD_STATE) | card state (u8) |
| 0x42 | READ_TEST | bonded | start (u8: 1 start, 0 ask) | result (u8: 0 waiting, 1 the machine read the disk, 2 not read within 60 s) |

An unknown op is answered `UNSUPPORTED`, and so is a command this build lacks.

### 4.1 Lists

- A page holds up to 16 entries, and fewer when the next entry would not fit in 1024 bytes.
- The cursor is opaque. Pass it back as it came. It is tied to the generation: when anything on the disk changes,
  an old cursor gives `BAD_CURSOR`, and the app starts again at the top.
- Hidden names are left out.

### 4.2 Generation

- `generation` (u32) grows with every change the stick sees on the disk:
  - its own writes;
  - the machine's writes, noticed after its 3 s quiet window;
  - a card being inserted or swapped.
- Compare it with the value you last saw to know whether your list is stale.

### 4.3 Sending a file

1. `SEND_BEGIN` with the final path, size and CRC-32 of the whole file.
   - The stick takes the disk from the machine (section 7). If the machine wrote in the last 3 s and did not
     eject, the answer is `BUSY_MACHINE`. Ask the person to try again; never retry automatically.
   - Free space must be size + 1 MiB, otherwise `NO_SPACE`.
   - The folder must exist. `EMB/Embf` always does: the stick creates it whenever it mounts a disk.
   - A new SEND_BEGIN on the same link ends that link's earlier transfer.
2. Send the bytes from offset 0:
   - BLE: Data characteristic.
   - Wi-Fi and USB: SEND_CHUNK frames.

   Rules:
   - Keep at most `window` (8192) bytes beyond the last acknowledged offset.
   - The stick acks every 4096 contiguous bytes (SEND_ACK), and on a gap with the contiguous offset. Resend from
     that offset.
   - Duplicates and out-of-order bytes are dropped.
   - SEND_CHUNK answers every frame with the contiguous offset.
3. `SEND_COMMIT`. The stick checks size and CRC on the temporary file, then gives it its name. The response is the
   receipt; show the stored path, since rule 2 above may have added " (n)".
   - `XFER_INCOMPLETE` (body: the contiguous offset): bytes are missing. Send them and commit again.
   - `CRC_MISMATCH`: nothing was stored. Start again.
4. The disk goes back to the machine on every ending:
   - commit;
   - abort;
   - CRC failure;
   - card error;
   - 10 s without a chunk;
   - the link dropping.

   A dropped link always ends the transfer: there is no resume, so start that file again.

Only one device sends at a time. Another link gets `BUSY_OTHER_DEVICE` for SEND_BEGIN, DELETE, MOVE, TEST_FILE
and CARD_PREPARE until the first one commits or aborts.

To check a file later, use `STAT` (read only): exists, size and time. A machine that renamed or deleted it shows
up here.

### 4.4 Card preparation

- `CARD_STATE` gives the slot's state:

  | State | Name |
  |---|---|
  | 0 | NO_CARD |
  | 1 | OK |
  | 2 | UNREADABLE |
  | 3 | EXFAT_OR_NTFS |
  | 4 | FAT_NO_TABLE |
  | 5 | OTHER_TABLE |
  | 6 | TOO_BIG |
  | 7 | FS_BROKEN |

- `CARD_PREPARE` erases the card's partition table and writes a fresh layout:
  - an MBR with one partition at LBA 2048;
  - profile 0 is FAT32 with 4 KiB clusters, up to 4 GiB;
  - profile 1 is FAT16 with 32 KiB clusters, up to 1945 MiB;
  - the rest of the card stays unused.
- Get the person's explicit consent first and show them the size. `confirm` must equal the card size in MiB,
  otherwise the answer is `BAD_FRAME` and nothing is written.
- The machine loses the disk during the preparation and gets the new one afterwards.
- Then use `READ_TEST`:
  1. Send `start = 1`.
  2. Ask the person to open the machine's USB file list.
  3. Poll with `start = 0` every second or two: 1 means the machine read the disk.

  If the result is 2 on the FAT32 profile, offer profile 1 (older machines).

## 5. Result codes

| Code | Name | Meaning, and what the app does |
|---|---|---|
| 0 | OK | |
| 1 | BAD_FRAME | Malformed frame or body, a value out of range, or a CARD_PREPARE confirmation that does not match |
| 2 | UNSUPPORTED | Unknown op, or a feature this build does not have |
| 3 | VERSION | No common version; body = the stick's version |
| 4 | NOT_PAIRED | Needs an authenticated link |
| 5 | PAIRING_CLOSED | IDENTIFY unbonded, or the USB channel, outside the window |
| 6 | LOCKED_OUT | Reserved in v1: after 3 wrong passkeys the stick refuses pairing for 30 s at the BLE level |
| 10 | BUSY_MACHINE | The machine wrote within 3 s and has not ejected. Offer a manual retry |
| 11 | BUSY_OTHER_DEVICE | Another device is sending or changing files |
| 12 | BUSY_STICK | The stick is busy (preparing, re-mounting) |
| 20 | NO_CARD | No card and no internal disk |
| 21 | CARD_NEEDS_PREP | Card present but not usable: see CARD_STATE |
| 22 | CARD_ERROR | Card I/O failed, or the card's file system is broken |
| 23 | NO_SPACE | Not enough free space |
| 30 | BAD_PATH | Path rules (section 1) |
| 31 | NOT_FOUND | |
| 32 | EXISTS | Target exists and on conflict = 0 |
| 33 | BAD_CURSOR | Restart the list |
| 40 | XFER_UNKNOWN | No such live transfer (ended, timed out, or another link's) |
| 41 | XFER_INCOMPLETE | Body = contiguous bytes |
| 42 | CRC_MISMATCH | Nothing stored |
| 50 | INTERNAL | Firmware bug, logged on the stick's console |

DELETE and MOVE results per item use the same codes.

## 6. Identity and pairing

**Stick ID and colour**

- Let `h = SHA-256("silbap-stick-id" || 6-byte base MAC)`.
- `h[0..3]`, read as a big-endian u32, is reduced mod 30^4 and written as 4 symbols over
  `23456789ABCDEFGHJKMNPQRTUVWXYZ`, most significant first.
- Colour = `h[4] mod 8`, an index into the stick's fixed palette. The app should use the same 8 colours:

  | Index | Colour |
  |---|---|
  | 0 | red |
  | 1 | orange |
  | 2 | yellow |
  | 3 | green |
  | 4 | cyan |
  | 5 | blue |
  | 6 | purple |
  | 7 | pink |

  The RGB values, in index order, are E53935, FB8C00, FDD835, 43A047, 00ACC1, 1E88E5, 8E24AA and D81B60.
- Test vectors: `h[0..4]` all zero gives `2222`, colour 0. `h[0..3]` = 12 34 56 78 with `h[4]` = 13 gives `3VF8`,
  colour 5.

**Pairing window**

- The window opens in three ways:
  - holding the button for 2 s;
  - `OPEN_PAIRING` from a bonded device;
  - `FORGET_ALL`.
- A stick with no bonds opens it at every boot.
- It lasts 5 minutes. A passkey prompt lasts 60 s.
- 3 wrong passkeys lock pairing for 30 s.
- While the window is open:
  - the LCD shows the ID and a countdown, and during pairing the passkey;
  - the advertising flag bit0 is set.

**Bonds**

- At most 8. When a ninth device pairs, the bond used least recently is dropped.
- A Wi-Fi app key belongs to its bond and goes with it.

## 7. The machine and the disk

- The machine sees the card's volume as a USB disk.
- For every change the stick makes (send, delete, move, test file, preparation), the stick briefly takes the disk
  away from the machine, as an unplug:
  - for a send, from SEND_BEGIN to the end of the transfer;
  - for a batch DELETE or MOVE, once for the whole batch.
- It gives the disk back as a plug-in, so the machine reads the new contents.
- If the machine wrote within the last 3 s and did not eject, the stick refuses with `BUSY_MACHINE` and touches
  nothing.

## 8. Timing summary

| What | Value |
|---|---|
| Frame body | ≤ 1024 bytes |
| List page | ≤ 16 entries |
| Transfer idle timeout | 10 s |
| SEND_ACK interval | every 4096 contiguous bytes, and on a gap |
| Flow window | 8192 bytes |
| BLE data per write | MTU − 3 − 5 |
| SEND_CHUNK data | ≤ 1019 bytes |
| Machine quiet window | 3 s |
| Pairing window / passkey / lockout | 5 min / 60 s / 30 s after 3 wrong |
| IDENTIFY | 3 s |
| READ_TEST | 60 s |
| Wi-Fi handshake read / idle | 10 s / 60 s |
| Bonds | 8, LRU |
| BLE connections | 2, one sender at a time |
