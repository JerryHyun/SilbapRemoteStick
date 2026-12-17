#pragma once
/* Device glue the app link needs from the rest of the firmware, in one place (applink_dev.c). */
#include <stdbool.h>
#include <stdint.h>
#include "proto_cmd.h"

pc_store_t *applink_store(void);
void        applink_dev_close_link(int link, uint32_t gen);   /* BLE: end that connection if it is still gen */
void        applink_dev_unpair(const uint8_t addr[7]);   /* BLE: delete this peer's bond from NimBLE's store */
void        applink_dev_unpair_all(void);
void        applink_dev_adv_refresh(void);               /* BLE: re-set the "pairing open" advertising flag */
uint64_t    applink_dev_free_bytes(void);
uint8_t     applink_dev_card_state(void);                /* design 5.6 */
const char *applink_dev_version(void);
void        applink_dev_services(pc_store_t *s);         /* Wi-Fi and card preparation fill their commands */
