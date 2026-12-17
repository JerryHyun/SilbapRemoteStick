#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
/* What the stick keeps in NVS besides the app link's own namespace (bonds, name, Wi-Fi on/off: applink.c). The
 * card holds designs only (D2). */
typedef struct {
    bool auto_refresh;         /* re-present the disk after a change (refresh.c) */
    char wifi_ssid[33], wifi_pw[65];   /* WIFI_SET from a bonded device */
    int16_t tz_min;            /* minutes east of UTC, from the app's TIME_SET */
} settings_t;
/* NVS namespace "silbap"; strings are stored as blobs. Defaults: auto_refresh=true, tz_min=0, no Wi-Fi. */
void      settings_load(settings_t *s);
esp_err_t settings_save(const settings_t *s);
/* Erase the whole namespace except last_time (clock floor). */
void      settings_factory_reset(void);
/* Last known good time (Unix s) in its own NVS key "last_time", so the hourly update does not rewrite the settings.
 * load: leaves *out untouched and returns ESP_ERR_NVS_NOT_FOUND when never saved. */
esp_err_t settings_load_last_time(int64_t *out);
esp_err_t settings_save_last_time(int64_t t);
