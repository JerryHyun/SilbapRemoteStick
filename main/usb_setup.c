/* USB setup channel (design D6, 5.7, D7): the app protocol over a CDC-ACM interface beside mass storage, for a PC
 * without Bluetooth. The interface exists on the bus only while the pairing window is open (usb_msc.c switches the
 * descriptor set at a replug); at rest the device is mass storage only and these callbacks never fire. The protocol
 * answers only while the window is open (pc_link_t.kind == PC_LINK_USB; physical access is the authentication).
 * Frames travel as they are (the header carries the length); no extra framing. */
#include "usb_setup.h"
#include <string.h>
#include "applink.h"
#include "freertos/FreeRTOS.h"
#include "proto_frame.h"
#include "tusb_cdc_acm.h"

static uint8_t s_buf[PF_HDR + PF_MAX_BODY];
static size_t s_have;
static bool s_up;
static bool s_shape;                 /* the composite shape is enumerated */
static uint32_t s_gen;

static int send_frame(int link, uint32_t gen, const uint8_t *f, size_t n) {
    (void)link;
    if (!s_up || gen != s_gen) return -1;        /* a frame for an earlier session (I5) */
    size_t off = 0;
    while (off < n) {
        size_t w = tinyusb_cdcacm_write_queue(TINYUSB_CDC_ACM_0, f + off, n - off);
        if (!w && tinyusb_cdcacm_write_flush(TINYUSB_CDC_ACM_0, pdMS_TO_TICKS(100)) != ESP_OK) return -1;
        off += w;
    }
    return tinyusb_cdcacm_write_flush(TINYUSB_CDC_ACM_0, pdMS_TO_TICKS(100)) == ESP_OK ? 0 : -1;
}

static void on_rx(int itf, cdcacm_event_t *ev) {
    (void)ev;
    if (!s_shape) return;
    uint8_t tmp[64];
    size_t n = 0;
    if (tinyusb_cdcacm_read(itf, tmp, sizeof tmp, &n) != ESP_OK || !n) return;
    if (!s_up) { s_gen = applink_up(AL_LINK_USB, send_frame, 0, true, NULL); s_up = true; }
    for (size_t i = 0; i < n; i++) {
        if (s_have < sizeof s_buf) s_buf[s_have++] = tmp[i];
        if (s_have >= PF_HDR) {
            size_t len = (size_t)(s_buf[6] | s_buf[7] << 8);
            /* wait 0: never stall the TinyUSB task (and with it the machine's READ10/WRITE10); a full queue drops
             * the frame and the app times out and asks again (review I16) */
            if (len > PF_MAX_BODY) { applink_cmd(AL_LINK_USB, s_buf, PF_HDR, 0); s_have = 0; continue; }
            if (s_have == PF_HDR + len) { applink_cmd(AL_LINK_USB, s_buf, s_have, 0); s_have = 0; }
        }
    }
}

static void on_line(int itf, cdcacm_event_t *ev) {
    (void)itf;
    if (!ev->line_state_changed_data.dtr && s_up) { applink_down(AL_LINK_USB); s_up = false; s_have = 0; }
}

/* The shape changed (VBUS is down): leaving the composite ends the session, whatever the host did with DTR. */
void usb_setup_shape(bool cdc) {
    s_shape = cdc;
    if (!cdc && s_up) { applink_down(AL_LINK_USB); s_up = false; }
    s_have = 0;
}

esp_err_t usb_setup_init(void) {
    const tinyusb_config_cdcacm_t acm = { .usb_dev = TINYUSB_USBDEV_0, .cdc_port = TINYUSB_CDC_ACM_0,
                                          .callback_rx = on_rx, .callback_line_state_changed = on_line };
    return tusb_cdc_acm_init(&acm);
}
