#include "applink_dev.h"
#include <string.h>
#include "esp_app_desc.h"
#include "esp_mac.h"
#include "esp_vfs_fat.h"
#include "mbedtls/sha256.h"
#include "ble_link.h"
#include "refresh.h"
#include "stick_id.h"

void applink_dev_unpair(const uint8_t addr[7]) { ble_link_unpair(addr); }
void applink_dev_unpair_all(void) { ble_link_unpair_all(); }

uint64_t applink_dev_free_bytes(void) {
    uint64_t total = 0, fr = 0;
    if (esp_vfs_fat_info("/sd", &total, &fr) != ESP_OK) return 0;
    return fr;
}

uint8_t applink_dev_card_state(void) {
    refresh_status_t st;
    refresh_status(&st);
    if (!st.sd_ok) return 0;
    return st.fs_ok ? 1 : 7;
}

const char *applink_dev_version(void) { return esp_app_get_description()->version; }

void __attribute__((weak)) applink_dev_services(pc_store_t *s) { (void)s; }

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
