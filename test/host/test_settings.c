/* The defaults settings_load() hands out when NVS is empty, and that a stored value still overrides them. */
#include "t.h"
#include "settings.h"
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

int main(void) {
    T_RUN(defaults); T_RUN(stored_value_wins); T_RUN(round_trip); T_RUN(factory_reset_keeps_clock_floor);
    T_DONE();
}
