#include "settings.h"
#include <string.h>
#include "nvs.h"

#define NS "silbap"

static void get_str(nvs_handle_t h, const char *key, char *out, size_t cap) {
    char tmp[80];
    size_t n = sizeof tmp;
    if (cap > sizeof tmp || nvs_get_blob(h, key, tmp, &n) != ESP_OK || n >= cap) return;
    memcpy(out, tmp, n); out[n] = 0;
    out[strnlen(out, n)] = 0;                    /* an embedded NUL ends the string */
}
static esp_err_t set_str(nvs_handle_t h, const char *key, const char *v) { return nvs_set_blob(h, key, v, strlen(v)); }

/* Keys of the removed web build (review M15): the old Wi-Fi password sat there in plain text, the web password hash,
 * the setup AP password. Erased once at boot after the upgrade; nothing reads them. */
static void drop_legacy(void) {
    static const char *const old[] = { "wifi_ssid", "wifi_pw", "ap_pw", "pw_salt", "pw_hash", "rename", "lang",
                                       "ui_lang", NULL };
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return;
    bool any = false;
    for (int i = 0; old[i]; i++) any |= nvs_erase_key(h, old[i]) == ESP_OK;
    if (any) nvs_commit(h);
    nvs_close(h);
}

void settings_load(settings_t *s) {
    drop_legacy();
    memset(s, 0, sizeof *s);
    s->auto_refresh = true;
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return;
    uint8_t v;
    int16_t tz;
    if (nvs_get_u8(h, "autoref", &v) == ESP_OK) s->auto_refresh = v != 0;
    if (nvs_get_i16(h, "tz_min", &tz) == ESP_OK) s->tz_min = tz;
    get_str(h, "ssid", s->wifi_ssid, sizeof s->wifi_ssid);
    get_str(h, "wpw", s->wifi_pw, sizeof s->wifi_pw);
    nvs_close(h);
}

esp_err_t settings_save(const settings_t *s) {
    nvs_handle_t h;
    esp_err_t e = nvs_open(NS, NVS_READWRITE, &h);
    if (e != ESP_OK) return e;
    if ((e = nvs_set_u8(h, "autoref", s->auto_refresh)) == ESP_OK &&
        (e = nvs_set_i16(h, "tz_min", s->tz_min)) == ESP_OK &&
        (e = set_str(h, "ssid", s->wifi_ssid)) == ESP_OK &&
        (e = set_str(h, "wpw", s->wifi_pw)) == ESP_OK)
        e = nvs_commit(h);
    nvs_close(h);
    return e;
}

void settings_factory_reset(void) {
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return;
    int64_t lt; bool have_lt = nvs_get_i64(h, "last_time", &lt) == ESP_OK;   /* the clock floor survives a reset */
    nvs_erase_all(h);
    if (have_lt) nvs_set_i64(h, "last_time", lt);
    nvs_commit(h);
    nvs_close(h);
}

esp_err_t settings_load_last_time(int64_t *out) {
    nvs_handle_t h;
    esp_err_t e = nvs_open(NS, NVS_READONLY, &h);
    if (e != ESP_OK) return e;
    e = nvs_get_i64(h, "last_time", out);
    nvs_close(h);
    return e;
}
esp_err_t settings_save_last_time(int64_t t) {
    nvs_handle_t h;
    esp_err_t e = nvs_open(NS, NVS_READWRITE, &h);
    if (e != ESP_OK) return e;
    if ((e = nvs_set_i64(h, "last_time", t)) == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e;
}

esp_err_t settings_load_rotation(uint8_t *out) {
    nvs_handle_t h;
    esp_err_t e = nvs_open(NS, NVS_READONLY, &h);
    if (e != ESP_OK) return e;
    uint8_t v;
    e = nvs_get_u8(h, "rot", &v);
    nvs_close(h);
    if (e != ESP_OK) return e;
    if (v > 3) return ESP_ERR_NVS_NOT_FOUND;
    *out = v;
    return ESP_OK;
}
esp_err_t settings_save_rotation(uint8_t rot) {
    nvs_handle_t h;
    esp_err_t e = nvs_open(NS, NVS_READWRITE, &h);
    if (e != ESP_OK) return e;
    if ((e = nvs_set_u8(h, "rot", rot & 3u)) == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e;
}
