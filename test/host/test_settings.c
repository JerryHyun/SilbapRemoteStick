/* The defaults settings_load() hands out when NVS is empty, and that a stored value still overrides them. */
#include "t.h"
#include "settings.h"
#include "nvs.h"
#include "nvs_stub.h"
#include <string.h>

static void defaults(void) {
    nvs_stub_reset();
    settings_t s;
    memset(&s, 0xEE, sizeof s);                /* settings_load must fully overwrite the struct */
    settings_load(&s);
    T_EQ_INT(s.auto_refresh, true);
    T_EQ_INT(s.tz_min, 0);
    T_EQ_STR(s.wifi_ssid, "");
    T_EQ_STR(s.wifi_pw, "");
}

static void stored_value_wins(void) {
    nvs_stub_reset();
    nvs_stub_set_u8("autoref", 0);
    settings_t s;
    settings_load(&s);
    T_EQ_INT(s.auto_refresh, false);
}

static void round_trip(void) {
    nvs_stub_reset();
    settings_t s;
    settings_load(&s);
    s.tz_min = -540;
    s.auto_refresh = false;
    strcpy(s.wifi_ssid, "net");
    strcpy(s.wifi_pw, "password1");
    T_EQ_INT(settings_save(&s), 0);
    settings_t r;
    settings_load(&r);
    T_EQ_INT(r.tz_min, -540);
    T_EQ_INT(r.auto_refresh, false);
    T_EQ_STR(r.wifi_ssid, "net");
    T_EQ_STR(r.wifi_pw, "password1");
}

static void factory_reset_keeps_clock_floor(void) {
    nvs_stub_reset();
    settings_t s;
    settings_load(&s);
    s.auto_refresh = false;
    strcpy(s.wifi_ssid, "net");
    T_EQ_INT(settings_save(&s), 0);
    T_EQ_INT(settings_save_last_time(1761800000), 0);
    settings_factory_reset();
    settings_t r;
    settings_load(&r);
    T_EQ_INT(r.auto_refresh, true);            /* reset returns to the default */
    T_EQ_STR(r.wifi_ssid, "");                 /* Wi-Fi forgotten (D8) */
    int64_t t = 0;
    T_EQ_INT(settings_load_last_time(&t), 0);
    T_EQ_INT(t, 1761800000);
}

/* Review M15: the old web build's keys (a plain-text Wi-Fi password among them) are gone after the first load. */
static void legacy_keys_erased(void) {
    nvs_stub_reset();
    nvs_handle_t h; nvs_open("silbap", NVS_READWRITE, &h);
    nvs_set_blob(h, "wifi_pw", "hunter22", 8); nvs_set_blob(h, "ap_pw", "12345678", 8); nvs_set_u8(h, "lang", 1);
    settings_t s; settings_load(&s);
    char b[16]; size_t n = sizeof b;
    T_CHECK(nvs_get_blob(h, "wifi_pw", b, &n) != ESP_OK);
    n = sizeof b; T_CHECK(nvs_get_blob(h, "ap_pw", b, &n) != ESP_OK);
    uint8_t v; T_CHECK(nvs_get_u8(h, "lang", &v) != ESP_OK);
}

static void rotation_round_trip(void) {
    nvs_stub_reset();
    uint8_t r = 9;
    T_CHECK(settings_load_rotation(&r) != 0);   /* never saved: not found, the caller's default stays */
    T_EQ_INT(r, 9);
    T_EQ_INT(settings_save_rotation(3), 0);
    T_EQ_INT(settings_load_rotation(&r), 0);
    T_EQ_INT(r, 3);
    T_EQ_INT(settings_save_rotation(6), 0);     /* only the low two bits are kept */
    T_EQ_INT(settings_load_rotation(&r), 0);
    T_EQ_INT(r, 2);
    nvs_stub_set_u8("rot", 200);                /* a corrupt value reads as "not saved" */
    r = 1;
    T_CHECK(settings_load_rotation(&r) != 0);
    T_EQ_INT(r, 1);
    settings_factory_reset();
    T_CHECK(settings_load_rotation(&r) != 0);   /* a factory reset forgets the rotation */
}

int main(void) {
    T_RUN(rotation_round_trip);
    T_RUN(defaults); T_RUN(stored_value_wins); T_RUN(round_trip); T_RUN(factory_reset_keeps_clock_floor); T_RUN(legacy_keys_erased);
    T_DONE();
}
