# Third-party notices

SilbapRemoteStick includes or adapts the following works. Copy each project's
full license text into `licenses/` when its code or data is first added.

| Component | Use | License |
|---|---|---|
| [MainasuK/RemoteUSB](https://github.com/MainasuK/RemoteUSB) | base firmware: LCD, LED (its web UI and WebDAV server were adapted here earlier and have since been removed); main/esp_lcd_st7735.c/.h are LilyGO's T-Dongle-S3 factory ST7735 panel driver, vendored unchanged from its main/ ([licenses/RemoteUSB-MIT.txt](licenses/RemoteUSB-MIT.txt)) | MIT |
| [robbellie/embroidery-stick](https://github.com/robbellie/embroidery-stick) | ideas and adapted code: the VBUS-off replug and its 500 ms hold (main/usb_msc.c, main/refresh.c, main/refresh_policy.h); earlier also virtual FAT, captive portal, Web Tools layout. **Its MIT license text is not in this repository yet** (no copy was available offline): copy the project's LICENSE to `licenses/embroidery-stick-MIT.txt` before a release | MIT |
| [ESP-IDF](https://github.com/espressif/esp-idf), esp_tinyusb, mdns | framework and components | Apache-2.0 |
| [TinyUSB](https://github.com/hathach/tinyusb) | USB stack | MIT |
| [ESP Web Tools](https://github.com/esphome/esp-web-tools) | browser flasher page | Apache-2.0 |
| [GNU Unifont](https://unifoundry.com/unifont/) | LCD font glyph bitmaps, compiled from unifont-16.0.04.hex into main/font_data.c by tools/gen_font.py (OFL option) ([licenses/Unifont-OFL.txt](licenses/Unifont-OFL.txt)) | SIL OFL 1.1 (dual-licensed) |

The Ark Pixel font listed here before was never part of the firmware (the LCD glyphs are Unifont's; checked
against every commit since v1.0), so it is no longer listed.
