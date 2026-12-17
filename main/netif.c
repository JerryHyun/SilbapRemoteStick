/* Wi-Fi as an app-only carrier (design.md D4, 5.7): station mode only, off by default, switched by WIFI_ENABLE
 * from a bonded device and configured by WIFI_SET. No setup access point. mDNS announces "stick-<id>.local" with
 * the _hooploop._tcp service the app connects to (wifi_link.c). */
#include "netif.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "mdns.h"
#include "nvs.h"
#include "stick_id.h"

static const char *TAG = "net";

#define NVS_NS     "applink"
#define RETRY_MS   5000

static settings_t *s_set;
static SemaphoreHandle_t s_mtx;
static esp_netif_t *s_sta;
static volatile bool s_on, s_running, s_connected;
static char s_ip[16], s_host[24];
static esp_timer_handle_t s_retry;

void net_mac_hex(char out[13]) {
    uint8_t m[6] = { 0 };
    esp_efuse_mac_get_default(m);
    snprintf(out, 13, "%02X%02X%02X%02X%02X%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
}

static void apply_config(void) {
    wifi_config_t c;
    memset(&c, 0, sizeof c);
    strncpy((char *)c.sta.ssid, s_set->wifi_ssid, sizeof c.sta.ssid);
    strncpy((char *)c.sta.password, s_set->wifi_pw, sizeof c.sta.password);
    c.sta.threshold.authmode = s_set->wifi_pw[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    c.sta.pmf_cfg.capable = true;
    esp_wifi_set_config(WIFI_IF_STA, &c);
}

static void retry_cb(void *arg) { (void)arg; if (s_on && s_running && !s_connected) esp_wifi_connect(); }

static void on_wifi(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg; (void)base; (void)data;
    if (id == WIFI_EVENT_STA_START && s_set->wifi_ssid[0]) esp_wifi_connect();
    else if (id == WIFI_EVENT_STA_DISCONNECTED) {
        s_connected = false;
        s_ip[0] = 0;
        if (s_on) esp_timer_start_once(s_retry, (uint64_t)RETRY_MS * 1000);
    }
}

static void on_ip(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg; (void)base;
    if (id != IP_EVENT_STA_GOT_IP) return;
    ip_event_got_ip_t *e = data;
    snprintf(s_ip, sizeof s_ip, IPSTR, IP2STR(&e->ip_info.ip));
    s_connected = true;
    ESP_LOGI(TAG, "online: %s (%s.local)", s_ip, s_host);
}

static void wifi_run(bool on) {
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (on && !s_running && s_set->wifi_ssid[0]) {
        apply_config();
        if (esp_wifi_start() == ESP_OK) s_running = true;
    } else if (!on && s_running) {
        esp_wifi_stop();
        s_running = false;
        s_connected = false;
        s_ip[0] = 0;
    }
    xSemaphoreGive(s_mtx);
}

void net_start(settings_t *s, bool forced_setup) {
    (void)forced_setup;
    s_set = s;
    s_mtx = xSemaphoreCreateMutex();
    nvs_handle_t h;
    uint8_t on = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) { nvs_get_u8(h, "wifi_on", &on); nvs_close(h); }
    s_on = on != 0;
    char id[STICK_ID_LEN + 1];
    stick_id_get(id, NULL);
    snprintf(s_host, sizeof s_host, "stick-%s", id);
    for (char *p = s_host; *p; p++) *p = (char)tolower((unsigned char)*p);
    if (esp_netif_init() != ESP_OK) return;
    esp_err_t e = esp_event_loop_create_default();
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) return;
    s_sta = esp_netif_create_default_wifi_sta();
    esp_netif_set_hostname(s_sta, s_host);
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    if (esp_wifi_init(&cfg) != ESP_OK) { ESP_LOGE(TAG, "Wi-Fi init failed: app over Wi-Fi is off"); return; }
    esp_wifi_set_storage(WIFI_STORAGE_RAM);       /* the credentials live in our settings, not the driver's NVS */
    esp_wifi_set_mode(WIFI_MODE_STA);
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_ip, NULL);
    const esp_timer_create_args_t ta = { .callback = retry_cb, .name = "wifi-retry" };
    esp_timer_create(&ta, &s_retry);
    if (mdns_init() == ESP_OK) {
        mdns_hostname_set(s_host);
        mdns_txt_item_t txt[] = { { "id", NULL }, { "v", "1" } };
        static char idt[STICK_ID_LEN + 1];
        memcpy(idt, id, sizeof idt);
        txt[0].value = idt;
        mdns_service_add(NULL, "_hooploop", "_tcp", NET_APP_PORT, txt, 2);
    }
    wifi_run(s_on);
    ESP_LOGI(TAG, "Wi-Fi app carrier %s", s_on ? "on" : "off (default)");
}

net_state_t net_state(void) {
    if (!s_running) return NET_OFF;
    return s_connected ? NET_ONLINE : NET_CONNECTING;
}
void net_ip(char *out, size_t sz) { snprintf(out, sz, "%s", s_connected ? s_ip : ""); }
int net_rssi(void) {
    wifi_ap_record_t r;
    return s_connected && esp_wifi_sta_get_ap_info(&r) == ESP_OK ? r.rssi : 0;
}
const char *net_hostname(void) { return s_host; }
bool net_on(void) { return s_on; }

bool net_local_peer(uint32_t peer_ip_be) {
    esp_netif_ip_info_t ii;
    if (!s_sta || esp_netif_get_ip_info(s_sta, &ii) != ESP_OK || !ii.netmask.addr) return false;
    return (peer_ip_be & ii.netmask.addr) == (ii.ip.addr & ii.netmask.addr);
}

uint8_t net_app_enable(bool on) {
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) { nvs_set_u8(h, "wifi_on", on); nvs_commit(h); nvs_close(h); }
    s_on = on;
    wifi_run(on);
    return (uint8_t)net_state();
}

esp_err_t net_apply_credentials(const char *ssid, const char *pw) {
    settings_t t = *s_set;
    snprintf(t.wifi_ssid, sizeof t.wifi_ssid, "%s", ssid);
    snprintf(t.wifi_pw, sizeof t.wifi_pw, "%s", pw);
    esp_err_t e = settings_save(&t);
    if (e == ESP_OK) {
        memcpy(s_set->wifi_ssid, t.wifi_ssid, sizeof t.wifi_ssid);
        memcpy(s_set->wifi_pw, t.wifi_pw, sizeof t.wifi_pw);
        if (s_running) { wifi_run(false); wifi_run(true); }
        else if (s_on) wifi_run(true);
    }
    memset(&t, 0, sizeof t);
    return e;
}

/* Kept for the web code until stage 7 removes it. */
bool net_low_power(void) { return false; }
void net_allowed_hosts(const char **out, size_t max) {
    if (!max) return;
    static char ip[16];
    net_ip(ip, sizeof ip);
    size_t i = 0;
    if (ip[0] && i + 1 < max) out[i++] = ip;
    out[i] = NULL;
}
