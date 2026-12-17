#pragma once
#include "settings.h"
/* BOOT button (GPIO0). Rules live in button_policy.c (all timings are written down in button_policy.h): a short press
 * (< 1 s) asks the LCD what it means (turns the picture while the pairing or code picture is up, otherwise forces a
 * refresh); held 2 s opens the pairing window; held 15 s shows the release-to-reset picture and the factory reset
 * runs when the button is RELEASED between 15 s and 20 s (release after 20 s cancels). The LCD and the LED show every
 * phase (lcd_ui owns them; this task only reports the button). s is the live settings struct from app_main; it must
 * outlive the task. Start it only after boot is finished: holding GPIO0 at power-on enters the ROM download mode. */
void button_start(settings_t *s);
