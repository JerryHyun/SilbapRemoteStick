/* Wi-Fi as an app-only carrier (design.md D4, 5.7): station mode only, off by default, switched by WIFI_ENABLE
 * from a bonded device and configured by WIFI_SET. No setup access point. mDNS announces "stick-<id>.local" with
 * the _hooploop._tcp service the app connects to (wifi_link.c). */
#include "netif.h"
#include "diag.h"
#include "esp_heap_caps.h"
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
#include "lcd_ui.h"
#include "nvs.h"
#include "stick_id.h"

static const char *TAG = "net";

#define NVS_NS     "applink"
#define RETRY_MS   5000
#define DHCP_MS    30000                 /* associated but no address by then: drop and retry (review-2 Minor) */

static settings_t *s_set;
static SemaphoreHandle_t s_mtx;
static esp_netif_t *s_sta;
static volatile bool s_on, s_running, s_connected;
static char s_ip[16], s_host[24];
static esp_timer_handle_t s_retry, s_dhcp;
static bool s_stack;
static bool s_stack_failed;               /* the Wi-Fi stack could not be brought up (memory): visible, and BLE is untouched */
static bool s_netif_up, s_events_up;      /* steps of stack_up that must not run twice if a later step failed */
/* Free internal heap that must remain once the driver and mDNS are up (BLE links, protocol buffers and a send need it):
 * below this the Wi-Fi stack is taken down again rather than starving the app link (design.md, RAM budget). */
#define WIFI_KEEP_FREE (24u * 1024u)
static uint8_t s_fail_reason;             /* net_fail_reason(), from the IDF disconnect reason */
static bool s_fail_shown;                /* LE_WIFI_FAILED once per run of failures, not every 5 s retry */                     /* the Wi-Fi driver, netif and mDNS are up (only once Wi-Fi is first on) */
static char s_id[STICK_ID_LEN + 1];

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
static void dhcp_cb(void *arg) {
    (void)arg;
    if (s_running && !s_connected) { ESP_LOGW(TAG, "no address from DHCP: reconnecting"); esp_wifi_disconnect(); }
}

static void on_wifi(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg; (void)base;
    if (id == WIFI_EVENT_STA_START && s_set->wifi_ssid[0]) esp_wifi_connect();
    else if (id == WIFI_EVENT_STA_CONNECTED) {
        esp_timer_stop(s_dhcp);
        esp_timer_start_once(s_dhcp, (uint64_t)DHCP_MS * 1000);   /* GOT_IP stops it */
    } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
        esp_timer_stop(s_dhcp);
        switch (((wifi_event_sta_disconnected_t *)data)->reason) {
        case WIFI_REASON_AUTH_FAIL: case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT: case WIFI_REASON_HANDSHAKE_TIMEOUT:
        case WIFI_REASON_MIC_FAILURE: case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
        case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD: s_fail_reason = 1; break;   /* the network is there, the security does not fit */
        case WIFI_REASON_NO_AP_FOUND: s_fail_reason = 2; break;
        default: s_fail_reason = 3; break;
        }
        if (s_on && !s_connected && !s_fail_shown) { s_fail_shown = true; lcd_ui_event(LE_WIFI_FAILED); }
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
    esp_timer_stop(s_dhcp);
    s_connected = true;
    s_fail_shown = false;
    s_fail_reason = 0;
    ESP_LOGI(TAG, "online: %s (%s.local)", s_ip, s_host);
}

/* The driver, netif, event handlers and mDNS, brought up the first time Wi-Fi is switched on: with Wi-Fi off (the
 * default) none of it runs, so its RAM and the radio time it shares with BLE are not spent (review-2 leftover). */
static void stack_failed(char step, int code) {
    diag_note('Z', step * 100 + code);   /* Z<step><code>: 1 netif/event loop, 2 driver init, 3 driver start, 4 too little heap left */
    s_stack_failed = true;
    s_fail_reason = 3;
    if (!s_fail_shown) { s_fail_shown = true; lcd_ui_event(LE_WIFI_FAILED); }
    diag_heap("Wi-Fi stack failed");
}

static bool stack_up(void) {
    if (s_stack) return true;
    if (!s_netif_up) {
        if (esp_netif_init() != ESP_OK) { stack_failed(1, 1); return false; }
        esp_err_t e = esp_event_loop_create_default();
        if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) { stack_failed(1, 2); return false; }
        s_sta = esp_netif_create_default_wifi_sta();
        if (!s_sta) { stack_failed(1, 3); return false; }
        esp_netif_set_hostname(s_sta, s_host);
        s_netif_up = true;
    }
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_err_t we = esp_wifi_init(&cfg);
    if (we != ESP_OK) { ESP_LOGE(TAG, "Wi-Fi init failed (%s): app over Wi-Fi is off", esp_err_to_name(we)); stack_failed(2, (int)(we & 0xFF)); return false; }
    esp_wifi_set_storage(WIFI_STORAGE_RAM);       /* the credentials live in our settings, not the driver's NVS */
    esp_wifi_set_mode(WIFI_MODE_STA);
    if (!s_events_up) {
        esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi, NULL);
        esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_ip, NULL);
        const esp_timer_create_args_t ta = { .callback = retry_cb, .name = "wifi-retry" };
        esp_timer_create(&ta, &s_retry);
        const esp_timer_create_args_t td = { .callback = dhcp_cb, .name = "wifi-dhcp" };
        esp_timer_create(&td, &s_dhcp);
        s_events_up = true;
    }
    bool mdns = mdns_init() == ESP_OK;
    if (mdns) {
        mdns_hostname_set(s_host);
        mdns_txt_item_t txt[] = { { "id", s_id }, { "v", "2" } };   /* PROTO_VERSION (protocol.md 3.2) */
        mdns_service_add(NULL, "_hooploop", "_tcp", NET_APP_PORT, txt, 2);
    }
    diag_heap("Wi-Fi stack");
    if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) < WIFI_KEEP_FREE) {
        if (mdns) mdns_free();
        esp_wifi_deinit();
        stack_failed(4, 0);
        return false;
    }
    s_stack_failed = false;
    s_stack = true;
    return true;
}

static void wifi_run(bool on) {
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (on && !s_running && s_set->wifi_ssid[0] && stack_up()) {
        apply_config();
        esp_err_t se = esp_wifi_start();
        if (se == ESP_OK) s_running = true;
        else stack_failed(3, (int)(se & 0xFF));
    } else if (!on && s_running) {
        esp_timer_stop(s_dhcp);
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
    stick_id_get(s_id, NULL);
    snprintf(s_host, sizeof s_host, "stick-%s", s_id);
    for (char *p = s_host; *p; p++) *p = (char)tolower((unsigned char)*p);
    wifi_run(s_on);
    ESP_LOGI(TAG, "Wi-Fi app carrier %s", s_on ? "on" : "off (default): the Wi-Fi stack is not started");
}

uint8_t net_fail_reason(void) { return s_stack_failed ? 3 : s_connected || !s_running ? 0 : s_fail_reason; }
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
/* The network name only (the LCD shows it); never the password.  A copy taken while WIFI_SET rewrites it may mix the
 * two names for one frame: display only, the next sample is whole. */
void net_ssid(char *out, size_t sz) { snprintf(out, sz, "%s", s_set ? s_set->wifi_ssid : ""); }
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
    s_fail_reason = 0;                           /* a new run: the old reason is not shown until the next failure */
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
        s_fail_reason = 0;
        s_fail_shown = false;                    /* new credentials: their first failure is shown */
        if (s_running) { wifi_run(false); wifi_run(true); }
        else if (s_on) wifi_run(true);
    }
    memset(&t, 0, sizeof t);
    return e;
}

