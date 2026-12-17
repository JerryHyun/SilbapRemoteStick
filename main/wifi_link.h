#pragma once
/* App protocol over TCP (port NET_APP_PORT) with a per-bond key handshake; see wifi_link.c and protocol.md. */
#include "proto_cmd.h"
void wifi_link_start(void);                 /* after net_start() and applink_start() */
void wifi_link_services(pc_store_t *s);     /* WIFI_SET, WIFI_ENABLE, Wi-Fi state in INFO */
