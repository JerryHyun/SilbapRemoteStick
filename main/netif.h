#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"
#include <stdint.h>
#include "settings.h"
typedef enum { NET_OFF, NET_CONNECTING, NET_ONLINE } net_state_t;
/* Wi-Fi as the app's carrier only (design D4): station mode, off until a bonded device sends WIFI_ENABLE, mDNS
 * "_hooploop._tcp". Never blocks on the network; failures are logged and leave the USB disk untouched. */
void        net_start(settings_t *s, bool forced_setup);
net_state_t net_state(void);
uint8_t     net_fail_reason(void);               /* the last join failure: 0 none, 1 wrong password, 2 network not found, 3 other */
void        net_ip(char *out, size_t sz);        /* STA IP, "" when not online */
int         net_rssi(void);                      /* dBm of the STA link, 0 when not connected */
const char *net_hostname(void);                  /* mDNS name, "stick-<id>" */
void        net_ssid(char *out, size_t sz);      /* the saved network name (never the password), "" when none */
esp_err_t   net_apply_credentials(const char *ssid, const char *pw);   /* WIFI_SET: save + reconnect; returns the settings_save result */
void        net_mac_hex(char out[13]);           /* base MAC, 12 uppercase hex digits */
#define NET_APP_PORT 7301                        /* the app's TCP port (wifi_link.c, protocol.md) */
bool        net_on(void);                        /* WIFI_ENABLE state (NVS), off by default */
uint8_t     net_app_enable(bool on);             /* WIFI_ENABLE: persists, starts/stops the station; returns net_state() */
bool        net_local_peer(uint32_t peer_ip_be); /* the peer is on the station's own subnet */
