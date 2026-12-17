#pragma once
/* BLE GATT transport of the app protocol on NimBLE (docs/app-link/protocol.md "BLE"). */
#include <stdint.h>
void ble_link_start(void);                       /* after applink_start() */
void ble_link_unpair(const uint8_t addr[7]);     /* addr = identity address type + 6 bytes */
void ble_link_unpair_all(void);
void ble_link_close(int link, uint32_t gen);       /* end that connection if it still is generation gen */
void ble_link_adv_refresh(void);                 /* the pairing window opened or closed */
