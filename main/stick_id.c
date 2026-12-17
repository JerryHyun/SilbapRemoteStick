#include "stick_id.h"

/* Red, orange, yellow, green, teal, blue, purple, pink: hues far apart on the ST7735 and in the app. */
const uint32_t stick_colour_rgb[STICK_COLOURS] = {
    0xE53935, 0xFB8C00, 0xFDD835, 0x43A047, 0x00ACC1, 0x1E88E5, 0x8E24AA, 0xD81B60,
};

void stick_id_from_hash(const uint8_t h[32], char id[STICK_ID_LEN + 1], uint8_t *colour) {
    static const char A[] = STICK_ID_ALPHABET;
    uint32_t v = ((uint32_t)h[0] << 24 | (uint32_t)h[1] << 16 | (uint32_t)h[2] << 8 | h[3]) % 810000u;   /* 30^4 */
    for (int i = STICK_ID_LEN - 1; i >= 0; i--) { id[i] = A[v % 30u]; v /= 30u; }
    id[STICK_ID_LEN] = 0;
    if (colour) *colour = (uint8_t)(h[4] % STICK_COLOURS);
}
