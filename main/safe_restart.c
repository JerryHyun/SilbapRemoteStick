/* Release-before-restart. The decision is restart_gate's (host-tested); this file only samples the pin, paints the
 * prompt and restarts. See safe_restart.h. */
#include "safe_restart.h"
#include <string.h>
#include "board.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "applink.h"
#include "lcd_ui.h"
#include "restart_gate.h"

#define POLL_MS 10

static const char *TAG = "restart";

/* Row 2 carries the Korean instruction, row 3 the one-word English one; no address, no bars. The view is published
 * on every poll because lcd_ui uses a published view for one pass only, then samples the system again. */
static void show_release_prompt(void) {
    lcd_view_t v;
    memset(&v, 0, sizeof v);
    strcpy(v.ssid, "손을 떼세요");
    strcpy(v.notice, "Release");
    v.bars = -1;
    lcd_ui_publish(&v);
}

void safe_restart(const char *why) {
    ESP_LOGW(TAG, "restart requested (%s): waiting until the BOOT button is released", why ? why : "?");
    /* The pin may not be configured yet if a restart is ever asked for before button_start(): same config. */
    gpio_config_t c = { .pin_bit_mask = BIT64(BOARD_BTN), .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE };
    gpio_config(&c);
    /* A send that is open now is aborted the normal way first, so the restart never cuts a commit (review-2 I3).
     * A card operation can hold the protocol task up to ~10 s (a remount); past that the restart goes ahead and the
     * next mount's recovery (fcommit.c) finishes or undoes whatever the commit had done. */
    if (!applink_end_all(12000)) ESP_LOGW(TAG, "the app link did not stop in time: restarting anyway");
    rg_state_t st;
    rg_begin(&st);
    bool prompted = false;
    for (;;) {
        bool pressed = gpio_get_level(BOARD_BTN) == 0;
        uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
        rg_decision_t d = rg_step(&st, pressed, now);
        if (d == RG_RESTART) break;
        if (d == RG_WAIT_RELEASE && !prompted) {
            ESP_LOGI(TAG, "BOOT is held: showing the release prompt");
            prompted = true;
        }
        if (prompted) show_release_prompt();     /* also while settling: no flash of the normal screen before the reset */
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    }
    ESP_LOGW(TAG, "restarting (%s)", why ? why : "?");
    esp_restart();
}
