/* BOOT button (GPIO0). Polls, debounces and delegates every decision to the pure button_policy module. The task only
 * reports the button to lcd_ui (which draws the hold ring, the red ring and the release picture and sets the LED)
 * and runs the actions the policy names:
 *   - held to 2 s: the pairing window opens (once per press);
 *   - released in [50 ms, 1 s): a short press: lcd_ui decides between turning the picture and a forced refresh;
 *   - released in [15 s, 20 s): the factory reset (erase + restart through safe_restart); nothing is erased while
 *     the button is down, and a release at 20 s or later cancels.
 * The task never returns and never blocks on anything but the poll delay (factory_reset() ends in a restart). */
#include "button.h"
#include <string.h>
#include "board.h"
#include "applink.h"
#include "button_policy.h"
#include "lcd_ui.h"
#include "refresh.h"
#include "safe_restart.h"
#include "settings.h"
#include "driver/gpio.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define POLL_MS         10
#define DEBOUNCE_MS     20

static const char *TAG = "button";

static settings_t *s_set;
static bp_state_t s_bp;

/* The one erase + restart path: the settings, the app link's bonds, keys and name, the rotation, the clock floor.
 * Everything that must finish before the chip restarts (an in-flight transfer, ...) hooks in at safe_restart(). */
static void factory_reset(void) {
    settings_factory_reset();
    applink_factory_reset();          /* bonds, app keys, the stick's name (D8) */
    settings_save_last_time(0);       /* settings_factory_reset keeps last_time; 0 reads back as "no floor" */
    ESP_LOGW(TAG, "BOOT released after 15 s: factory reset");
    safe_restart("factory reset");
}

static void button_task(void *arg) {
    (void)arg;
    bool pressed = false;      /* debounced state */
    bool raw_prev = false;
    int stable = 0;
    int64_t t_down = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
        bool raw = gpio_get_level(BOARD_BTN) == 0;
        if (raw == raw_prev) { if (stable < 1000) stable++; } else { stable = 0; raw_prev = raw; }
        if (raw != pressed && stable * POLL_MS >= DEBOUNCE_MS) {
            pressed = raw;
            int64_t now = esp_timer_get_time() / 1000;
            if (pressed) {
                t_down = now;
                bp_reset(&s_bp);
                lcd_ui_button(true, 0);
            } else {
                lcd_ui_button(false, 0);
                switch (bp_on_release((unsigned)(now - t_down))) {
                case BP_REFRESH:
                    /* D7: a short press ends "connect" (the CDC channel goes). The refresh is asked for first, so the one
                     * replug that the shape change causes serves it too. */
                    if (lcd_ui_short_press() == LS_ACT_REFRESH) refresh_request(REFRESH_FORCED);
                    applink_window_close();
                    break;
                case BP_FACTORY_RESET: factory_reset(); break;   /* never returns */
                case BP_NONE:
                case BP_PAIR: break;                             /* a bounce, or a hold the loop below handled */
                }
            }
            continue;
        }
        if (!pressed) continue;
        unsigned held = (unsigned)((esp_timer_get_time() / 1000) - t_down);
        lcd_ui_button(true, held);
        if (bp_on_hold(&s_bp, held) == BP_PAIR) applink_window_open();   /* D7: "connect" at 2 s, while held */
    }
}

void button_start(settings_t *s) {
    s_set = s;
    gpio_config_t c = { .pin_bit_mask = BIT64(BOARD_BTN), .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE };
    gpio_config(&c);
    xTaskCreate(button_task, "button", 4096, NULL, 3, NULL);   /* settings_t copies + NVS calls need more than the old 2048 */
}
