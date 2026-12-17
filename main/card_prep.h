#pragma once
/* Card preparation (CARD_PREPARE / CARD_STATE / READ_TEST) on the device; layout in card_layout.c. */
#include <stdint.h>
#include "proto_cmd.h"
uint8_t card_prep_state(void);           /* design 5.6 */
void    card_prep_services(pc_store_t *s);
