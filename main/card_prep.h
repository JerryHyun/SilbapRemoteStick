#pragma once
/* Card preparation (CARD_PREPARE / CARD_STATE / READ_TEST) on the device; layout in card_layout.c. */
#include <stdint.h>
#include "proto_cmd.h"
uint8_t card_prep_state(void);           /* design 5.6; never touches the card (the last classification) */
/* From the refresh task's card poll (review-2 I10): classifies the raw card at most every 5 s while no volume is
 * mounted (or the internal disk serves), so the protocol task never waits for a card probe. */
void    card_prep_poll(void);
/* From the refresh task when the volume of a card it serves stopped being usable: classifies that card on the open
 * mount (no unmount, no second card init), so card_prep_state can say why (design 5.6). */
void    card_prep_classify_mounted(void);
void    card_prep_services(pc_store_t *s);
uint64_t card_prep_card_bytes(void);     /* for the LCD: the card's size, 0 unknown; never touches the card */
int     card_prep_profile_running(void); /* for the LCD: CARD_PREPARE's profile while it writes, else -1 */
