# App link: wire protocol, version 2

This is everything the app needs to talk to a HoopLoop Remote Stick (리모트 스틱).
Words used here: **pairing** (페어링) is the one-time Bluetooth introduction of a phone or computer; the
**connection code** (연결 코드) is the 6-digit number the stick shows on its screen during pairing (Bluetooth calls it
the passkey). Section 9 lists what changed from version 1. It describes what the firmware on branch `app-link` does,
not what it might do later. Where it differs from `design.md`, this file is right; a mismatch with the code is a
bug in one of the two. Code: `main/proto_frame.*` (frame), `main/proto_cmd.*` (commands), `main/listing.c`,
`main/xfer.*` (transfers), `main/ble_link.c`, `main/wifi_link.c`, `main/usb_setup.c` (transports),
`main/applink_core.c` (pairing window, bonds, acks; OS-free), `main/applink.c` (the task around it).

## 1. Conventions

- All integers are little-endian: u8, u16, u32, u64.
- A `str` is a u8 length followed by that many UTF-8 bytes. There is no NUL, and a NUL byte inside is
  `BAD_FRAME`. The longest string is 255 bytes; most fields have a lower limit, given below.
- A path is relative to the disk root and `/`-separated, 1 to 64 bytes. The root folder is `""`, allowed only
  where noted. These are all refused with `BAD_PATH`:
  - a leading or trailing `/`, or an empty segment;
  - a `.` or `..` segment, or any segment that starts with `.`;
  - a backslash or a control byte.

  Names starting with `.` belong to the stick (`.hooploop`; an old `.silbap` folder is left as it is): they are
  never listed and cannot be addressed, neither by their 8.3 alias (such as `HOOPLO~1`). The stick's own short-lived
  files `~HLxxxxx.NEW`, `~HLxxxxx.OLD` and `~HLGxxxx.TMP` (x hex) are not listed either, and a path naming one is
  `BAD_PATH`.
- CRC-32 is zlib's `crc32()`: reflected polynomial 0xEDB88320, init and final xor 0xFFFFFFFF.

## 2. Frame

```
offset size field
0      1    ver      2 (PROTO_VERSION)
1      1    op       request: the command; response: op | 0x80; notification: 0x7F
2      2    seq      request id chosen by the app, echoed in the response; 0 in notifications
4      1    status   0 in requests; the result code (section 5) in responses
5      1    flags    0 when sent (bit0 is reserved for multi-frame responses, never set in version 2); unknown bits are ignored on receipt
6      2    len      body length, at most 1024
8      len  body
```

Rules:

- Every request gets exactly one response frame with the same `seq`. Responses are always a single frame.
- A request with `op` ≥ 0x80, `op` = 0x7F, a nonzero `status`, or `len` > 1024 is answered
  `BAD_FRAME` with an empty body.
- A frame whose `ver` is not 2 is answered `VERSION` (section 4, HELLO).
- Tolerance (design.md 5.1), both sides: bytes after a command's known fields are ignored (a shorter body is
  `BAD_FRAME`); unknown `flags` bits are ignored and the stick sends 0; an unknown `op` is answered `UNSUPPORTED`
  and the link stays up; the app ignores an unknown notification kind and unknown HELLO capability bits. Fields a
  command knows are still checked exactly.
- An error response has an empty body. There are three exceptions:
  - `VERSION` carries the stick's version (u8).
  - `XFER_INCOMPLETE` carries the contiguous byte count (u32).
  - `EXISTS` from `CARD_PREPARE` carries the counts (section 4, CARD_PREPARE).
- Notifications use op 0x7F and seq 0. The first body byte is the kind. Version 2 sends one kind:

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
- A response or notification frame goes out as notifications of at most min(MTU-3, 512) bytes. Join them by the
  header's `len`.
- Before the link is encrypted, a request frame longer than 96 bytes is dropped (only HELLO and IDENTIFY are
  allowed then, and both are short).
- Frames on one connection never interleave.
- The stick offers MTU 517. Negotiate the MTU before sending files: the data chunk size follows it.

**Security**

LE Secure Connections only, with passkey entry (the connection code):

- The stick's IO capability is DisplayOnly, with MITM protection and bonding. Legacy pairing and Just Works are
  refused at the pairing request (security level 4).
- The stick shows a fresh random 6-digit connection code on its LCD for every attempt; the user types it on the
  phone or computer. A code is never shown twice in a row.
- When a bonded device reconnects, the stick asks for encryption itself.
- A link is paired exactly while the connection itself is encrypted, authenticated and bonded to a bond the stick holds
  (main/ble_auth.c). The stick reads that from the connection, at every encryption event and before it refuses a
  write as NOT_PAIRED, not from the status of the last event: a failed second attempt on a link that is still
  encrypted changes nothing.

To pair, read the Pair characteristic:

- iOS starts pairing by itself when that read fails with Insufficient Authentication.
- Android may call `createBond()` first.

The stick refuses pairing outside the pairing window (section 6): it disconnects at the passkey step. A wrong
code, a cancel or a timeout changes nothing on the stick: there is no lockout, the window stays open, and the
next attempt gets a new code.

An encrypted link that is not an authenticated bond of this stick is dropped and the stick deletes the bond. This
covers Just Works pairing and bonds the stick has evicted.

When a phone has forgotten the stick but the stick still holds the old bond, re-pairing works only while the
window is open.

**Connection limits**

The stick has two BLE connection slots, and a stranger in radio range needs no pairing to connect. So:

- An unauthenticated connection is closed 60 s after it opened, frames or not, unless a pairing attempt is running.
- An authenticated connection is closed after 60 s without a frame. An app that keeps the link open sends HELLO
  (or any command) at least every 50 s.
- At most one connection is unauthenticated: when a second unauthenticated device connects, the older one is closed
  (unless it connected less than 3 s ago, the time a bonded phone needs to encrypt, or a pairing attempt is running;
  then the newcomer is closed). One slot is always free for a bonded phone.
- A response is never sent on a later connection that took the same slot.

**Data writes**

Each Data write is `xfer id (u8), offset (u32), bytes`. Bytes per write: at most min(MTU-3, 512) - 5 (an
attribute value is at most 512 bytes). The SEND_BEGIN answer gives this as `max chunk`.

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
  `_hooploop._tcp`, TXT `id=XXXX`, `v=2`.
- It accepts only peers on its own subnet, and only while Wi-Fi is enabled. It serves one session at a time.
- Who gets the handshake first (so a stranger on the network cannot keep your app out):
  - The whole handshake has **one deadline of 2.5 s**, not one per read. A peer that dribbles bytes is cut then.
  - Connections wait in a table of 4. A handshake that has run for 1 s gives way as soon as another connection waits.
  - A peer address holds one entry: reconnecting replaces its own earlier connection and gains no turn.
  - A session that is already authenticated is never displaced; connections that arrive during a session are refused
    and must retry.
  - Worst case before your handshake starts, with one other address trying to block you: **1 s** (k other addresses:
    k seconds, up to 3; with 4 other addresses the table is full and you are refused: retry after 1 s).
    A client should treat a connection closed before the first byte as "try again in about 1 s".

**Handshake**

Timeout: 2.5 s for the whole handshake (read and write steps together). After the handshake, 60 s idle.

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
- The tag proves integrity and origin; frames are **not encrypted**.

**What someone on the same Wi-Fi network can and cannot do**

- They can read everything after the handshake: file names, folder names, file contents, sizes and CRCs, the
  stick's name, card state and free space. Use Wi-Fi on a home network only.
- They cannot read the app key or the Wi-Fi password: both are set only over BLE (encrypted) or the USB cable,
  never over Wi-Fi (`WRONG_LINK`, below).
- They cannot forge or change a frame (the HMAC tag), replay one (the per-direction counter, and a fresh session
  key from both nonces for every connection), or open a session without a bond's key. That includes `CARD_PREPARE`:
  without the key they can neither send one, alter the profile, size or erase byte of one in flight, nor replay a
  recorded one, in this session or a later one. They can only read it (and see that a format was asked), delay or
  drop it, or reset the connection (the app then sees a failed format request).
- They can stop the traffic (drop packets, reset the connection). The app then sees a dropped link.
- Commands refused on Wi-Fi with `WRONG_LINK`: `APP_KEY_SET`, `WIFI_SET`, `OPEN_PAIRING` and `FORGET_ALL`. They
  need BLE (`APP_KEY_SET` and `WIFI_SET` also work on the USB cable). `CARD_STATE` and `CARD_PREPARE` are allowed on an authenticated Wi-Fi session
  (owner, 2026-12-18; the same code path as on BLE).
- Why there is no encryption: an AEAD cipher (AES-GCM or ChaCha20-Poly1305) is small on the stick (mbedTLS is
  already linked), but the stdlib-only test client has no AES or ChaCha, and the host test harness would need
  mbedTLS built for the host. Encryption can come as a new protocol version without changing the handshake.
- A peer that stops reading gets its connection closed after 2 s of blocked sending.

### 3.3 USB setup channel (only while the pairing window is open)

- One firmware build. At rest the stick is mass storage only. While the pairing window is open it re-enumerates
  as mass storage + a CDC-ACM serial port (another USB product id, 0x4003 instead of 0x4002), and back to mass
  storage only when the window closes. The re-enumeration waits until the machine has not written for 3 s, so the
  serial port can show up a few seconds after the window opened, never before.
- The cable only hands over the Wi-Fi details (owner, 2026-12-18). The commands allowed on it are exactly `HELLO`,
  `INFO`, `APP_KEY_SET`, `WIFI_SET` and `WIFI_ENABLE`; every other command, card and file commands included, is
  answered `WRONG_LINK`. Format and send go over Bluetooth or Wi-Fi. `INFO` carries the Wi-Fi state and the join
  reason, so the app can read the result.
- A stick with no bonds boots directly in the composite shape (no extra disconnect after boot).
- The serial port can drop and come back inside the window. Any other replug (a send from the phone, a card swap,
  the machine-write refresh, a short press) takes the stick off the bus for at least 500 ms and it enumerates as
  composite again. The stick keeps the USB session (it sees no DTR change), so after the port returns the app reopens
  it and carries on with the next command; a reply that was in flight is lost, so ask again (HELLO is safe at any
  time). A half-received frame is dropped at every such cycle. Only closing the window, or DTR dropping, ends the
  session.
- Frames travel on the serial port as they are; the header's `len` delimits them.
- The window closes for these reasons: a BLE bond completed, the setup finished (`APP_KEY_SET` was stored and the
  app closed the port), 5 minutes, a short press, a factory reset. Every command then answers `PAIRING_CLOSED` at
  once, and the port disappears at the next re-enumeration (the link ends with it).
- File data uses SEND_CHUNK.
- Every command is answered `PAIRING_CLOSED` unless the pairing window is open. Inside the window the link counts
  as authenticated: physical access is the proof.
- Use it to send `APP_KEY_SET` and `WIFI_SET`. `APP_KEY_SET` on USB creates a bond of its own named "USB". After
  that, use Wi-Fi.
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
| 0x01 | HELLO | open | min version (u8), max version (u8), app caps (u32), platform word (str ≤32, e.g. "iPad"; never a person's name). No common version: `VERSION` with the stick's version (u8) | version (u8), stick caps (u32, bit0 = this document), firmware version (str), stick ID (str, 4), colour (u8), name (str ≤16), window open (u8) |
| 0x02 | INFO | bonded | – | disk kind (u8: 0 none, 1 card, 2 internal), card state (u8), total bytes (u64), free bytes (u64), generation (u32), bond count (u8), busy (u8: 1 = another device is sending), busy platform (str, empty; while no other device sends the stick may put a short diagnostic here, `d:` then letter-number pairs naming what failed last, main/diag.h; apps ignore it), Wi-Fi state (u8: 0 off, 1 connecting, 2 online), Wi-Fi reason (u8, trailing: why the last join failed: 0 none or unknown, 1 wrong password or the network's security does not fit, 2 network not found, 3 other; 0 while online) |
| 0x03 | IDENTIFY | window | – | – (3 s: LCD alternating every 0.5 s between the stick's colour with its ID and the ID on black, LED blinking 2 Hz in the colour) |
| 0x04 | RENAME | bonded | name (str ≤16) | – |
| 0x05 | OPEN_PAIRING | bonded, BLE only | – | seconds left (u16) |
| 0x06 | FORGET_ME | bonded | – | – (this device's bond is deleted after the response is sent; every other open session of that bond, such as Wi-Fi, stops being authenticated then, and so does one whose bond a new pairing evicts) |
| 0x07 | FORGET_ALL | bonded, BLE only | – | – (all bonds deleted, window opened; files and name kept) |
| 0x10 | LIST | bonded, card | folder (path or ""), cursor (8 bytes, zeros = start), flags (u8, 0) | generation (u32), entries in folder (u32), next cursor (8 bytes, zeros = end), count (u8 ≤16), count × {name (str), size (u32), kind (u8: 0 file, 1 folder)}. Flags other than 0, or a bad cursor length: `BAD_FRAME` |
| 0x11 | STAT | bonded, card | path | exists (u8), size (u32), generation (u32). Read only: never detaches the disk |
| 0x12 | DELETE | bonded, card | count (u8, 1..32), count × path | generation (u32), free bytes (u64), count × result (u8, section 4.5) |
| 0x13 | MOVE | bonded, card | count (u8, 1..32), count × {from (path), to folder (path or "")} | generation (u32), count × result (u8, section 4.5). Never overwrites |
| 0x20 | SEND_BEGIN | bonded, card | path, size (u32), crc32 (u32), on conflict (u8: 0 fail with EXISTS, 1 replace, 2 add " (n)") | xfer id (u8), max chunk (u16), window (u16, 8192), resume offset (u32, always 0) |
| 0x21 | SEND_STATUS | bonded | xfer id (u8) | contiguous bytes (u32), state (u8: 1 receiving, 2 all bytes in) |
| 0x22 | SEND_COMMIT | bonded, card | xfer id (u8) | receipt (section 4.3) |
| 0x23 | SEND_ABORT | bonded | xfer id (u8) | – |
| 0x24 | TEST_FILE | bonded, card | folder (path or "") | as SEND_COMMIT, for `TEST.TXT` (36 bytes, `HoopLoop Stitch: this stick works.\r\n`; an older one of that size is replaced, any other `TEST.TXT` is kept and the test file is numbered `TEST (2).TXT`) |
| 0x25 | SEND_CHUNK | bonded, card | xfer id (u8), offset (u32), bytes (at most 1019) | contiguous bytes (u32). For Wi-Fi; BLE uses the Data characteristic |
| 0x30 | WIFI_SET | bonded, not Wi-Fi | SSID (str 1..32), password (str: empty for an open network, else 8..64) | – (never echoed anywhere) |
| 0x31 | WIFI_ENABLE | bonded | on (u8) | Wi-Fi state (u8) |
| 0x32 | APP_KEY_SET | bonded, not Wi-Fi | key (32 random bytes) | – (stored with this link's bond; on USB the one bond "USB", replaced by a new key) |
| 0x40 | CARD_STATE | bonded | – | card state (u8), card bytes (u64), exposed bytes (u64), profile (u8) |
| 0x41 | CARD_PREPARE | bonded, BLE or Wi-Fi | profile (u8: 0 FAT32 ≤4 GiB, 1 FAT16 ≤1945 MiB), confirm (u32: card size in MiB, `card bytes >> 20` from CARD_STATE), erase (u8: 1 = the person confirmed that files may be erased) | card state (u8); `EXISTS` carries files (u32), folders (u32), flags (u8: bit0 or more, bit1 unknown contents) |
| 0x42 | READ_TEST | bonded | start (u8: 1 start, 0 ask) | result (u8: 0 waiting, 1 the machine read past the root folder, 2 not read within 60 s) |

An unknown op is answered `UNSUPPORTED`, and so is a command this build lacks. A request body with bytes left over
after its fields is `BAD_FRAME`.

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
     eject, the answer is `BUSY_MACHINE`. A refused `SEND_BEGIN` wrote nothing and opened no transfer, so asking
     again cannot store a file twice: the app asks again about once a second for up to 15 s (the gate opens after
     3 s without a host write and 1 s without a host read; a host that reads without pause stops counting after
     10 s), then tells the person. It never repeats anything else by itself: not a transfer that began, not a
     commit.
   - Free space must be size + 1 MiB, otherwise `NO_SPACE`.
   - The folder must exist, except `EMB/Embf`, which the stick creates when a send goes there.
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
3. `SEND_COMMIT`. The stick closes the temporary file, reads it back from the card, checks size and CRC on what is
   really on the card, then gives it its name. The response is the receipt:

   | Field | Type | Meaning |
   |---|---|---|
   | folder | str | the folder it was stored in (`""` = root) |
   | name | str | the stored name |
   | original | str | the name the app asked for |
   | name changed | u8 | 1 when name ≠ original |
   | reason | u8 | bits: 1 the name existed and " (n)" was added; 2 characters FAT cannot hold were replaced, trailing dots and spaces removed, or a Windows device name (`CON`, `PRN`, `AUX`, `NUL`, `COM1`-`COM9`, `LPT1`-`LPT9`, `COM¹²³`, `LPT¹²³` before the first dot, any case) given a leading `_`; 4 reserved (shortened; never set by this firmware) |
   | bytes | u32 | size on the card |
   | crc32 | u32 | CRC of the bytes read back |

   Show the stored name when `name changed` is 1, with the reason. The EXISTS check for on-conflict 0 uses the
   stored (FAT-safe) name. It is made at SEND_BEGIN and again at the commit, on the card as it is then: a file the
   machine saved in between makes the commit answer `EXISTS`, the received bytes are dropped and the machine's file
   stays as it is. Ask the person, then send again with another on-conflict.
   - `READ_ONLY`: the card refused writes. The stick tests every card with one small write when it mounts it; a
     card that fails it answers `READ_ONLY` to every SEND_BEGIN, DELETE, MOVE and RENAME until it is replaced.
   - `XFER_INCOMPLETE` (body: the contiguous offset): bytes are missing. Send them and commit again.
   - `CRC_MISMATCH`: nothing was stored (also when the bytes read back from the card differ). Start again.
4. The disk goes back to the machine on every ending:
   - commit;
   - abort;
   - CRC failure;
   - card error;
   - 10 s without new bytes (repeated or out-of-range chunks do not count);
   - the link dropping.

   A dropped link always ends the transfer: there is no resume, so start that file again.

Only one device sends at a time. Another link gets `BUSY_OTHER_DEVICE` for SEND_BEGIN, DELETE, MOVE, TEST_FILE
and CARD_PREPARE until the first one commits or aborts.

To check a file later, use `STAT` (read only): exists and size. A machine that renamed or deleted it shows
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
- Without `erase = 1` refused with `EXISTS`, nothing written, when the card holds files: counted on a card the stick
  mounts (the body gives files and folders, capped at 5000 entries: flags bit0 "or more"); on a FAT or exFAT card it
  cannot mount (another partition layout, a superfloppy) any entry in the root folder but the label counts (body
  counts 0, flags bit1 "unknown contents"); so does any card with no FAT/exFAT volume the stick can read (NTFS, GPT, unknown content) that is not blank. Blank means LBA 0, LBA 1, LBA 2048 and the last LBA are each all 0x00 or all 0xFF; only a blank card is prepared without `erase = 1`. The format also zeroes the card's last sector (a GPT backup header). Without `erase = 1` these also answer `EXISTS`: a mounted card with any folder other than the stick's own layout folders `EMB` and `EMB/Embf` (`fs_layout_dirs`; a card holding only those, empty, is an empty card: no `EXISTS`, no dialogs; a file inside them counts), flags bit1 when a folder could not be read, and a card whose MBR entries 1 to 3 are not empty (flags bit1). Hidden names differ on purpose: the mounted count skips the stick's own hidden names (`.hooploop`, `.silbap`, names `fs_hidden_name` hides), the unmounted root check skips only entries that are both hidden and system (`System Volume Information`). With `erase = 1` and the size confirmed the
  card is formatted whatever it held. The app asks the person twice before it sends `erase = 1` (design.md 8.1).
- Refused with `BUSY_STICK` while this link has a send open (end it with SEND_ABORT or the commit first), and with
  `BUSY_OTHER_DEVICE` while another device sends.
- Then use `READ_TEST`:
  1. Send `start = 1`.
  2. Ask the person to open the machine's USB file list.
  3. Poll with `start = 0` every second or two: 1 means the machine read the disk.

  If the result is 2 on the FAT32 profile, offer profile 1 (older machines).

### 4.5 DELETE and MOVE results

Each item gets its own code; one failing item does not stop the others. All paths are checked first: one bad path
refuses the whole batch with `BAD_PATH` and nothing is touched.

| Code | DELETE | MOVE |
|---|---|---|
| OK | deleted (a folder with everything in it) | moved |
| NOT_FOUND | no such file or folder | no such source, or the target folder does not exist |
| EXISTS | – | a file or folder with the same name is already in the target folder; nothing is overwritten |
| BAD_PATH | – | moving a folder into itself |
| READ_ONLY | the card refused the write (lock switch, write-protected card) | same |
| CARD_ERROR | I/O error | same |

## 5. Result codes

| Code | Name | Meaning, and what the app does |
|---|---|---|
| 0 | OK | |
| 1 | BAD_FRAME | Malformed frame or body, a value out of range, or a CARD_PREPARE confirmation that does not match |
| 2 | UNSUPPORTED | Unknown op, or a feature this build does not have |
| 3 | VERSION | No common version; body = the stick's version |
| 4 | NOT_PAIRED | Needs an authenticated link |
| 5 | PAIRING_CLOSED | IDENTIFY unbonded, or the USB channel, outside the window |
| 6 | – | Retired (was LOCKED_OUT in version 1; there is no lockout). Never sent |
| 7 | WRONG_LINK | This command is not allowed on this link (on Wi-Fi: section 3.2). Use BLE (or the USB cable for the commands it allows, section 3.3) |
| 10 | BUSY_MACHINE | The machine (or a computer) used the disk within the quiet window and has not ejected. For `SEND_BEGIN`: ask again about once a second for up to 15 s, then offer a manual retry (4.3). Everything else: a manual retry |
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
| 34 | READ_ONLY | The card refuses writes (lock switch or a write-protected card) |
| 35 | IN_USE | DELETE/MOVE (per item): the path is the folder the open send (of any link) writes into, or a folder above it, under any spelling (its 8.3 alias too). End the send first. RENAME of such a folder answers the same |
| 40 | XFER_UNKNOWN | No such live transfer (ended, timed out, or another link's) |
| 41 | XFER_INCOMPLETE | Body = contiguous bytes |
| 42 | CRC_MISMATCH | Nothing stored |
| 50 | INTERNAL | Firmware bug, logged on the stick's console |

DELETE and MOVE results per item use the same codes (section 4.5).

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
- It lasts 5 minutes. A connection code is shown for at most 60 s.
- Every pairing attempt gets a new random code. A wrong code, a cancel or a timeout stores nothing and leaves the
  window open; there is no lockout. (A 6-digit code guessed at random has a one-in-a-million chance per attempt,
  and each attempt needs a new BLE pairing, a few seconds each, inside a 5-minute window someone opened at the
  stick.)
- While the window is open:
  - the LCD shows the ID and a countdown, and during pairing the passkey;
  - the advertising flag bit0 is set.

**Bonds**

- At most 8. When a ninth device pairs, the BLE bond used least recently is dropped, but only after the ninth
  device's pairing succeeded and its keys are being stored. A failed ninth pairing drops nothing.
- The USB bond (from `APP_KEY_SET` on the cable) is not dropped for a BLE newcomer, and a new `APP_KEY_SET` on USB
  replaces it (there is one USB bond).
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

### 7.1 LCD error codes

The LCD has no words. When the firmware cannot continue normally it shows a red warning triangle and a two-digit
number (`01`..`99`, source: `LS_ERR_*` in `main/lcd_scene.h`). The LED blinks red at 5 Hz while it is shown. The number
is **not** sent over any link: the user reads it from the LCD, so the app should offer a way to type it in and then
explain it. The picture stays until the stick restarts (unplug and replug).

Other numbers on the LCD are not errors: the 4-character stick ID, the 6-digit connection code, the transfer percent
(`0`..`100`), the seconds left of a long button press (`7`..`1`) and the `m:ss` of the pairing window.

| Code | Meaning | What the user / app should do |
|---|---|---|
| `01` | USB start failed: the stick cannot present a disk to the machine. BLE and the button still work, so the app may still reach the stick, but no file can reach the machine. | Tell the user to unplug the stick, plug it in again (a different USB port or cable if it repeats) and to hold the button for a factory reset only if the number comes back every time. If it keeps coming back, offer "contact support" with the number `01` and the firmware version (HELLO answers it). |

No other code exists in this firmware version. A new code is added to `LS_ERR_*` and to this table in the same
change; the app must show a generic "error NN, restart the stick" for a number it does not know.

## 8. Timing summary

| What | Value |
|---|---|
| Frame body | ≤ 1024 bytes |
| List page | ≤ 16 entries |
| Transfer idle timeout | 10 s |
| SEND_ACK interval | every 4096 contiguous bytes, and on a gap |
| Flow window | 8192 bytes |
| BLE data per write | min(MTU − 3, 512) − 5 |
| Wi-Fi send blocked | 2 s, then the connection closes |
| SEND_CHUNK data | ≤ 1019 bytes |
| Machine quiet window | 3 s |
| Pairing window / connection code | 5 min / 60 s (no lockout) |
| IDENTIFY | 3 s |
| READ_TEST | 60 s |
| Wi-Fi handshake read / idle | 10 s / 60 s |
| BLE unauthenticated / authenticated idle | 60 s from connect / 60 s without a frame |
| Bonds | 8, LRU |
| BLE connections | 2, one sender at a time |
| READ_TEST counts | a read past the root folder's first cluster, ≥ 3 s after the start |

## 9. Changes from version 1

- Frame `ver` is 2; HELLO version range must include 2.
- LIST entries and STAT have no FAT time.
- SEND_COMMIT and TEST_FILE answer the receipt (folder, name, original, name changed, reason, bytes, crc32) instead
  of stored path, bytes, crc32, generation. The CRC is of the bytes read back from the card.
- New codes 7 `WRONG_LINK` and 34 `READ_ONLY`; code 6 `LOCKED_OUT` is retired. No pairing lockout.
- Wi-Fi refuses `APP_KEY_SET`, `WIFI_SET`, `OPEN_PAIRING`, `FORGET_ALL` (`CARD_PREPARE` was refused until 2026-12-18; now allowed). USB allows only `HELLO`, `INFO`, `APP_KEY_SET`, `WIFI_SET`, `WIFI_ENABLE`.
- MOVE never overwrites (`EXISTS` per item).
- BLE chunks and notifications are capped by the 512-byte attribute limit.
- `VERSION` answers carry the stick's version; nonzero LIST flags (the LIST request's own field) are `BAD_FRAME`; unknown frame `flags` bits are ignored (section 2).
- Review 2 (same version number, behaviour only): BLE connection limits (3.1); commit-time EXISTS check; READ_ONLY
  from the mount's write probe; CARD_PREPARE refused during the link's own send; `~HL*` names and 8.3 aliases of the
  stick's folder are `BAD_PATH`; the USB bond is replaced in place by a new APP_KEY_SET and never evicted.
- mDNS TXT `v=2`; BLE name `HoopLoop Stick XXXX`.
