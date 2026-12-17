#pragma once
/* Stick ID and colour (docs/app-link/design.md 6.1). Pure mapping from the 32-byte SHA-256 of
 * "silbap-stick-id" || base MAC to a 4-symbol ID and a colour index; frozen by test_stick_id.c and never changed
 * (the ID must stay stable across firmware versions). stick_id_get() (stick_id_esp.c) computes the hash on the device. */
#include <stdint.h>

#define STICK_ID_ALPHABET "23456789ABCDEFGHJKMNPQRTUVWXYZ"   /* 30 symbols: no 0 1 I L O S */
#define STICK_ID_LEN 4
#define STICK_COLOURS 8

/* RGB888 of the 8 colours, index = colour. Shared with the app (protocol.md). */
extern const uint32_t stick_colour_rgb[STICK_COLOURS];

void stick_id_from_hash(const uint8_t h[32], char id[STICK_ID_LEN + 1], uint8_t *colour);
/* Device only: the ID and colour of this stick (cached after the first call). */
void stick_id_get(char id[STICK_ID_LEN + 1], uint8_t *colour);
