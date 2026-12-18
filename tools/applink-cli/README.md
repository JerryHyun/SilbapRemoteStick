# applink-cli

Command-line test client for the HoopLoop Remote Stick's app link, protocol version 2. Python 3 standard library only.

    python3 tools/applink-cli/applink_cli.py [global options] COMMAND ...

## Links

- Wi-Fi: `--host stick-xxxx.local --key-file KEY` (TCP 7301, handshake and 16-byte HMAC tag per frame).
  Frames are authenticated but **not encrypted**. Use it on a home network only.
- USB setup channel: `--serial /dev/cu.usbmodemXXXX` (macOS) or `/dev/ttyACM0` (Linux). Opened raw with
  `os`/`termios`, no pyserial. Needs the pairing window open on the stick. The cable carries only `hello` (HELLO +
  INFO), `key-set` and the Wi-Fi setup; every other command answers WRONG_LINK there (owner, 2026-12-18). Files
  go over Wi-Fi (`--host`) or the loopback.
- Loopback: `--loopback build/host/applink_host --root DIR`. Spawns the host binary and speaks plain frames on
  its stdin/stdout. Used by the tests.

## Commands

- `hello`: HELLO, then INFO if the link is allowed (ID, colour, name, window, bonds, card, free space, Wi-Fi).
- `key-set --serial PORT --key-file F`: makes 32 random bytes, sends APP_KEY_SET, and saves the key to F
  (mode 0600) only when the stick accepts it. The key is never printed. Wi-Fi refuses it (WRONG_LINK).
- `list [FOLDER] [-R]`
- `send LOCAL [--to FOLDER] [--as NAME] [--on-conflict fail|replace|number]`: default folder is `EMB/Embf`
  for `.jef`, the root otherwise. Prints the receipt and checks size and CRC-32 against the local file.
- `delete PATH...` (rounds of 32), `move --to FOLDER PATH...`, `check PATH [--size N]`.

Exit code is nonzero on any non-OK result. BUSY_MACHINE is never retried: run the command again by hand.

## Tests

    python3 -I tools/applink-cli/test_applink_cli.py -v
    APPLINK_HOST=build/host/applink_host python3 -I tools/applink-cli/test_applink_cli.py -v

The loopback class runs only when `APPLINK_HOST` points at an existing binary.

## Bluetooth is not included

`bleak` is not installed here and this tool is stdlib only. A BLE transport would implement the same
`send(frame)` / `recv_frame()` interface: write request frames to the Command characteristic
(`6b5f0002-8a3c-4c1e-9d2b-5f7e3a1c0b00`), collect response and notification fragments from the Response
notify characteristic (`...0003...`) and join them by the header `len`. File bytes over BLE go through the
Data characteristic (`...0004...`), not SEND_CHUNK; SEND_CHUNK is for Wi-Fi and USB, which is all this tool uses.
