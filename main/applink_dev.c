#include "applink_dev.h"
#include <string.h>
#include "esp_app_desc.h"
#include "esp_mac.h"
#include "esp_vfs_fat.h"
#include "mbedtls/sha256.h"
#include "ble_link.h"
#include "card_prep.h"
#include "wifi_link.h"
#include "refresh.h"
#include "sdcard.h"
#include "stick_id.h"

void applink_dev_unpair(const uint8_t addr[7]) { ble_link_unpair(addr); }
void applink_dev_close_link(int link, uint32_t gen) { ble_link_close(link, gen); }
void applink_dev_unpair_all(void) { ble_link_unpair_all(); }
void applink_dev_adv_refresh(void) { ble_link_adv_refresh(); }

uint64_t applink_dev_free_bytes(void) {
    uint64_t total = 0, fr = 0;
    sdcard_lock();                               /* a coherency re-mount deletes the FATFS object (review I10) */
    esp_err_t e = esp_vfs_fat_info("/sd", &total, &fr);
    sdcard_unlock();
    return e == ESP_OK ? fr : 0;
}

uint8_t applink_dev_card_state(void) { return card_prep_state(); }

const char *applink_dev_version(void) { return esp_app_get_description()->version; }

void applink_dev_services(pc_store_t *s) { card_prep_services(s); wifi_link_services(s); }

/* 6.1: SHA-256("silbap-stick-id" || base MAC). Derived on every boot, never stored. */
void stick_id_get(char id[STICK_ID_LEN + 1], uint8_t *colour) {
    static char cid[STICK_ID_LEN + 1];
    static uint8_t ccol;
    if (!cid[0]) {
        uint8_t in[15 + 6], h[32];
        memcpy(in, "silbap-stick-id", 15);
        esp_efuse_mac_get_default(in + 15);
        mbedtls_sha256(in, sizeof in, h, 0);
        stick_id_from_hash(h, cid, &ccol);
    }
    memcpy(id, cid, sizeof cid);
    if (colour) *colour = ccol;
}
