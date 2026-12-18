#include "tusb.h"
#include "tinyusb.h"
#include "sdkconfig.h"
#include "esp_rom_gpio.h"
#include "soc/gpio_pins.h"
#include "soc/gpio_sig_map.h"
#if CONFIG_SILBAP_DEV_CDC
#include "tusb_cdc_acm.h"
#include "tusb_console.h"
#endif
#include "usb_msc.h"
#include "stack_mark.h"
#include "usb_setup.h"
#include "disk_gate.h"
#include "netif.h"
#include "sdcard.h"
#include "esp_timer.h"
#include "esp_log.h"
#include <string.h>

static volatile msc_state_t s_state = MSC_BUSY;   /* never claim NO_MEDIUM before main decides */
static card_vol_t s_vol;                          /* the host-visible window; s_vol_set says it is valid */
static bool s_vol_set;
static volatile uint32_t s_last_read_ms;
static volatile uint32_t s_last_write_ms;
static volatile uint32_t s_watch_lba = UINT32_MAX, s_deep_read_ms;   /* READ_TEST (card_layout.h) */
/* What the host has said about letting go (eject, PREVENT/ALLOW) since it last enumerated: the disk gate counts an
 * eject as "the host let go". Written from the TinyUSB task, read by the refresh task: two bools, no lock needed. */
static dg_host_t s_host;
static dg_media_t s_media;                    /* a medium change still to report (review-3 I2) */
static dg_reads_t s_reads;                    /* review-2 I2: reads count in the gate */
static void vbus_set(bool on);

/* The two shapes of the device (design D7). At rest: mass storage only, the descriptor set the machines have always
 * seen (PID 0x4002, bcdDevice 0x0100). While the pairing window is open: the same mass storage interface (same number,
 * same endpoints) plus a CDC-ACM pair for the USB setup channel, with a PID and bcdDevice of its own so Windows
 * never matches the composite shape against the driver set cached for the other (esp_tinyusb's own warning in
 * usb_descriptors.c). Interface 0 and EP1 are the MSC in both; the CDC pair comes after it. */
#define PID_MSC    0x4002
#define PID_COMBO  0x4003
#define STR_MSC    4
#define STR_CDC    5
#define MSC_LEN    (TUD_CONFIG_DESC_LEN + TUD_MSC_DESC_LEN)
#define COMBO_LEN  (MSC_LEN + TUD_CDC_DESC_LEN)
#define DEV_DESC(cls, sub, proto, pid, bcd) { .bLength = sizeof(tusb_desc_device_t), .bDescriptorType = TUSB_DESC_DEVICE, \
    .bcdUSB = 0x0200, .bDeviceClass = cls, .bDeviceSubClass = sub, .bDeviceProtocol = proto, \
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE, .idVendor = USB_ESPRESSIF_VID, .idProduct = pid, .bcdDevice = bcd, \
    .iManufacturer = 1, .iProduct = 2, .iSerialNumber = 3, .bNumConfigurations = 1 }
static const tusb_desc_device_t DEV_MSC = DEV_DESC(0x00, 0x00, 0x00, PID_MSC, 0x0100);
static const tusb_desc_device_t DEV_COMBO = DEV_DESC(TUSB_CLASS_MISC, MISC_SUBCLASS_COMMON, MISC_PROTOCOL_IAD, PID_COMBO, 0x0101);
static const uint8_t CFG_MSC[] = {
    TUD_CONFIG_DESCRIPTOR(1, 1, 0, MSC_LEN, TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP, 100),
    TUD_MSC_DESCRIPTOR(0, STR_MSC, 0x01, 0x81, 64),
};
static const uint8_t CFG_COMBO[] = {
    TUD_CONFIG_DESCRIPTOR(1, 3, 0, COMBO_LEN, TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP, 100),
    TUD_MSC_DESCRIPTOR(0, STR_MSC, 0x01, 0x81, 64),
    TUD_CDC_DESCRIPTOR(1, STR_CDC, 0x82, 8, 0x03, 0x83, 64),
};
/* esp_tinyusb keeps one static descriptor table; this rewrites it. Not in a public header (include_private). */
esp_err_t tinyusb_set_descriptors(const tinyusb_config_t *config);
static tinyusb_config_t s_cfg;                    /* strings and flags, kept for the rewrite */
static bool s_cdc_on;                             /* the shape the host was last shown */
static bool s_want_cdc;                           /* the shape the next VBUS-off cycle brings back */

esp_err_t usb_msc_start(bool cdc) {
    /* Same string table as esp_tinyusb's default (usb_descriptors.c), with the serial = base MAC in hex.
     * The pointers are copied at install time but the strings must outlive the call: static. */
    static char serial[13];
    static const char *strs[8];
    static const char langid[2] = { 0x09, 0x04 };
    net_mac_hex(serial);
    strs[0] = langid;                                     /* 0: language English (0x0409) */
    strs[1] = CONFIG_TINYUSB_DESC_MANUFACTURER_STRING;
    strs[2] = CONFIG_TINYUSB_DESC_PRODUCT_STRING;
    strs[3] = serial;
    strs[STR_MSC] = CONFIG_TINYUSB_DESC_MSC_STRING;
    strs[STR_CDC] = CONFIG_TINYUSB_DESC_CDC_STRING;
    s_cfg.string_descriptor = strs;
    s_cfg.string_descriptor_count = STR_CDC + 1;
    s_want_cdc = cdc;
#if CONFIG_SILBAP_DEV_CDC
    s_want_cdc = true;                                    /* the development console needs its CDC port always */
#endif
    s_cfg.device_descriptor = s_want_cdc ? &DEV_COMBO : &DEV_MSC;
    s_cfg.configuration_descriptor = s_want_cdc ? CFG_COMBO : CFG_MSC;
    esp_err_t e = tinyusb_driver_install(&s_cfg);
    if (e != ESP_OK) return e;
    s_cdc_on = s_want_cdc;
    vbus_set(true);
#if CONFIG_SILBAP_DEV_CDC
    const tinyusb_config_cdcacm_t acm = { .usb_dev = TINYUSB_USBDEV_0, .cdc_port = TINYUSB_CDC_ACM_0 };
    e = tusb_cdc_acm_init(&acm);
    if (e != ESP_OK) return e;
    e = esp_tusb_init_console(TINYUSB_CDC_ACM_0);
#else
    e = usb_setup_init();                                 /* inert until a composite shape is enumerated */
    usb_setup_shape(s_cdc_on);
#endif
    return e;
}

bool usb_msc_cdc_on(void) { return s_cdc_on; }
/* The shape the next VBUS-off cycle brings back (refresh.c asks before every cycle, so each replug carries it). */
bool usb_msc_set_shape(bool cdc) {
#if !CONFIG_SILBAP_DEV_CDC
    s_want_cdc = cdc;
#else
    (void)cdc;
#endif
    return s_want_cdc;                                /* what will be shown (the development build is always CDC) */
}

void usb_msc_set_state(msc_state_t s) { s_state = s; }

/* Copy, never keep the pointer: sdcard_unmount() clears the volume behind it. */
void usb_msc_set_volume(const card_vol_t *v) {
    bool ok = v && v->sectors;
    if (ok) s_vol = *v;
    __atomic_store_n(&s_vol_set, ok, __ATOMIC_RELEASE);
}

uint32_t usb_msc_last_read_ms(void) { return s_last_read_ms; }
void usb_msc_watch_lba(uint32_t lba) { s_deep_read_ms = 0; s_watch_lba = lba; }
uint32_t usb_msc_deep_read_ms(void) { return s_deep_read_ms; }
uint32_t usb_msc_last_write_ms(void) { return s_last_write_ms; }
bool usb_msc_host_released(void) { return s_host.released; }
uint32_t usb_msc_read_burst_start_ms(void) { return s_reads.burst_start; }
/* Force the DWC2 controller's view of VBUS, the way robbellie/embroidery-stick does it
 * (main/app_main.c, usbd_vbus_enable): drive the three USB VBUS/session inputs from the GPIO matrix
 * constant sources instead of from a real VBUS pin. With no VBUS the controller drops off the bus
 * (SESSEND) and the host sees a genuine unplug, which is what makes it re-read the directory;
 * tud_disconnect() alone only releases D+ and some hosts debounce that away as a glitch. */
static void vbus_set(bool on) {
    const uint32_t in = on ? GPIO_MATRIX_CONST_ONE_INPUT : GPIO_MATRIX_CONST_ZERO_INPUT;
    esp_rom_gpio_connect_in_signal(in, USB_OTG_VBUSVALID_IN_IDX, 0);
    esp_rom_gpio_connect_in_signal(in, USB_SRP_BVALID_IN_IDX, 0);
    /* SESSEND is active-low in meaning: assert it (1) while the bus is gone. */
    esp_rom_gpio_connect_in_signal(on ? GPIO_MATRIX_CONST_ZERO_INPUT : GPIO_MATRIX_CONST_ONE_INPUT,
                                   USB_SRP_SESSEND_IN_IDX, 0);
}
void usb_msc_vbus(bool on) {
    if (on) {
        dg_host_attach(&s_host);   /* the host enumerates afresh: an old eject no longer counts */
        /* Just before the bus comes back, after the hold: no control request of the old enumeration is still in
         * flight, so none can read the descriptors while they are rewritten. The USB link follows the shape, so no
         * session outlives the CDC interface it ran on. */
        if (s_want_cdc != s_cdc_on) {
            s_cfg.device_descriptor = s_want_cdc ? &DEV_COMBO : &DEV_MSC;
            s_cfg.configuration_descriptor = s_want_cdc ? CFG_COMBO : CFG_MSC;
            if (tinyusb_set_descriptors(&s_cfg) == ESP_OK) s_cdc_on = s_want_cdc;
            else ESP_LOGE("usb_msc", "descriptor switch failed: the shape stays");
        }
    }
    usb_setup_shape(s_cdc_on);     /* any bus cycle: a half-received frame is gone, leaving the composite ends the link */
    vbus_set(on);
}
void tud_msc_inquiry_cb(uint8_t lun, uint8_t vid[8], uint8_t pid[16], uint8_t rev[4]) {
    (void)lun; memcpy(vid, "Silbap  ", 8); memcpy(pid, "RemoteStick     ", 16); memcpy(rev, "1.0 ", 4);
}
/* One gate for TEST UNIT READY, READ10 and WRITE10: no medium, busy, or a medium change still to report
 * (disk_gate.h, review-3 I2). False: the sense is set and the command fails. */
static bool media_ok(uint8_t lun) {
    bool ready = s_state == MSC_READY && __atomic_load_n(&s_vol_set, __ATOMIC_ACQUIRE);
    switch (dg_media_gate(&s_media, s_state != MSC_NO_MEDIUM, ready)) {
    case DG_CMD_NO_MEDIUM: tud_msc_set_sense(lun, SCSI_SENSE_NOT_READY, 0x3A, 0x00); return false;
    case DG_CMD_BUSY:      tud_msc_set_sense(lun, SCSI_SENSE_NOT_READY, 0x04, 0x01); return false;
    case DG_CMD_CHANGED:   tud_msc_set_sense(lun, SCSI_SENSE_UNIT_ATTENTION, 0x28, 0x00); return false;
    default:               return true;
    }
}
void usb_msc_media_changed(void) { dg_media_changed(&s_media); }
bool tud_msc_test_unit_ready_cb(uint8_t lun) { return media_ok(lun); }
void tud_msc_capacity_cb(uint8_t lun, uint32_t *count, uint16_t *size) {
    (void)lun;
    *count = __atomic_load_n(&s_vol_set, __ATOMIC_ACQUIRE) ? s_vol.sectors : 0;
    *size = 512;
}
/* The disk is writable on purpose: it is the machine's own 16 GiB FAT32 volume on the card, and a design saved
 * here has to survive the unplug. */
bool tud_msc_is_writable_cb(uint8_t lun) { (void)lun; return true; }
/* Accepted as before; an eject (LoEj=1, Start=0) is also recorded for the disk gate as "the host let go". */
bool tud_msc_start_stop_cb(uint8_t lun, uint8_t pc, bool start, bool eject) {
    (void)lun; (void)pc;
    dg_host_start_stop(&s_host, start, eject);
    return true;
}
/* READ10/WRITE10 are straight sector moves on the card, shifted by the partition's first LBA: the MBR and the
 * archival partition are never exposed. Both take sdcard_lock so the web side, FatFs and the presence poll never
 * interleave a transfer with them; the callback is not re-entered while it runs. */
int32_t tud_msc_read10_cb(uint8_t lun, uint32_t lba, uint32_t offset, void *buf, uint32_t n) {
    s_last_read_ms = (uint32_t)(esp_timer_get_time() / 1000);
    dg_host_read(&s_reads, s_last_read_ms);
    if (lba >= s_watch_lba) s_deep_read_ms = s_last_read_ms ? s_last_read_ms : 1;
    if (!media_ok(lun)) return -1;
    if (offset != 0 || (n % 512) != 0) {          /* 512-byte blocks only: TinyUSB never asks otherwise */
        tud_msc_set_sense(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x21, 0x00); return -1;
    }
    const uint32_t sectors = n / 512;
    if ((uint64_t)lba + sectors > s_vol.sectors) {
        tud_msc_set_sense(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x21, 0x00); return -1;
    }
    sdcard_lock();
    esp_err_t e = sdcard_read(buf, lba, sectors);
    sdcard_unlock();
    if (e != ESP_OK) {
        /* Known limitation: TinyUSB (msc_device.c proc_read_io_data, TUD_MSC_RET_ERROR) overwrites the sense with
         * medium-not-present (2/3A/00) after -1, so the host does not see 3/11/00. There is no hook for it. Hosts
         * gate on TEST UNIT READY anyway, so -1 stays. */
        ESP_LOGW("usb_msc", "read lba %lu+%lu failed: %s", (unsigned long)lba, (unsigned long)sectors, esp_err_to_name(e));
        tud_msc_set_sense(lun, SCSI_SENSE_MEDIUM_ERROR, 0x11, 0x00);
        return -1;
    }
    return (int32_t)n;
}
int32_t tud_msc_write10_cb(uint8_t lun, uint32_t lba, uint32_t offset, uint8_t *buf, uint32_t n) {
    s_last_write_ms = (uint32_t)(esp_timer_get_time() / 1000);
    dg_host_write(&s_host);                       /* a write means the host holds the disk again */
    if (!media_ok(lun)) return -1;                /* never an old card's FAT onto a new card */
    if (offset != 0 || (n % 512) != 0) {
        tud_msc_set_sense(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x21, 0x00); return -1;
    }
    const uint32_t sectors = n / 512;
    if ((uint64_t)lba + sectors > s_vol.sectors) {
        tud_msc_set_sense(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x21, 0x00); return -1;
    }
    sdcard_lock();
    esp_err_t e = sdcard_write(buf, lba, sectors);
    sdcard_unlock();
    if (e != ESP_OK) {
        ESP_LOGW("usb_msc", "write lba %lu+%lu failed: %s", (unsigned long)lba, (unsigned long)sectors, esp_err_to_name(e));
        tud_msc_set_sense(lun, SCSI_SENSE_MEDIUM_ERROR, 0x03, 0x0C);   /* WRITE ERROR */
        return -1;
    }
    stack_mark("after a WRITE10");               /* review-3 M1: the card I/O runs on TinyUSB's task */
    return (int32_t)n;
}
int32_t tud_msc_scsi_cb(uint8_t lun, uint8_t const cmd[16], void *buf, uint16_t n) {
    if (cmd[0] == SCSI_CMD_PREVENT_ALLOW_MEDIUM_REMOVAL) {
        dg_host_prevent_allow(&s_host, (cmd[4] & 0x01) != 0);   /* ALLOW after PREVENT = the host let go */
        return 0;
    }
    if (cmd[0] == 0x35 /* SYNCHRONIZE CACHE(10) */) return 0;
    if (cmd[0] == 0x5A /* MODE SENSE(10) */) {
        /* TinyUSB answers MODE SENSE(6) itself; (10) gets the same: an 8-byte header, no pages or block
         * descriptors. WP (0x80 in the device-specific parameter) is CLEAR: the disk is writable. Mode data
         * length counts the 6 bytes after it. Cut to the allocation length and the buffer. */
        static const uint8_t hdr[8] = { 0x00, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
        uint32_t alloc = (uint32_t)cmd[7] << 8 | cmd[8], len = sizeof hdr;
        if (len > alloc) len = alloc;
        if (len > n) len = n;
        memcpy(buf, hdr, len);
        return (int32_t)len;
    }
    tud_msc_set_sense(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x20, 0x00);
    return -1;
}
