#include "diag.h"
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs_flash.h"
#include "applink.h"
#include "ble_link.h"
#include "board.h"
#include "button.h"
#include "fsops.h"
#include "lcd.h"
#include "lcd_ui.h"
#include "led.h"
#include "netif.h"
#include "refresh.h"
#include "sdcard.h"
#include "settings.h"
#include "timekeep.h"
#include "usb_msc.h"
#include "wifi_link.h"
#include "stack_mark.h"

static const char *TAG = "main";
static settings_t s_set;

void app_main(void) {
    esp_err_t e = nvs_flash_init();
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        /* review-3 minor: not silent. Bonds, app keys and Wi-Fi settings are gone; the phone must pair again. */
        ESP_LOGE(TAG, "settings storage unreadable (%s): erased; pairings, app keys and Wi-Fi settings are lost",
                 esp_err_to_name(e));
        nvs_flash_erase();
        nvs_flash_init();
    }
    led_init();
    lcd_init();                                 /* before the settings load and the mount: black, not garbage, while the SD comes up */
    lcd_ui_start();                             /* the boot logo is up (and the LED yellow) while the SD card mounts; lcd_ui owns both */
    settings_load(&s_set);
    timekeep_start(&s_set);                     /* before the SD mount: FatFs stamps files with the guarded clock */
    fs_esp_init();                               /* before the mount: refresh_prepare_sd clears upload leftovers */

    /* No catalog and no VBUS swap: /sd is the machine's own FAT32 partition, so bringing the disk up is one mount
     * and then reading the partition window out of it. The host gets the very same sectors, nothing computed. */
    bool sd_ok = sdcard_mount() == ESP_OK;
    if (sd_ok) {
        sdcard_lock(); refresh_prepare_sd(); sdcard_unlock();
        usb_msc_set_volume(sdcard_volume());
    }
    if (usb_msc_start(applink_boot_window()) != ESP_OK) {
        /* No disk can be presented, but the UI lives on: the error picture, and the button task so the stick can still
         * be reset by hand (a plain `return` here used to leave a dark LCD and a red LED with nothing running). */
        ESP_LOGE(TAG, "USB start failed");
        lcd_ui_set_error(LS_ERR_USB);
        button_start(&s_set);
        lcd_ui_ready();
        return;
    }
    if (sd_ok) {
        usb_msc_set_state(MSC_READY);            /* already mounted: no BUSY window at boot */
        ESP_LOGI(TAG, "ready at %lld ms", esp_timer_get_time() / 1000);
    } else {
        usb_msc_set_state(MSC_NO_MEDIUM);        /* USB stays up reporting NO MEDIUM; refresh retries */
        ESP_LOGW(TAG, "no SD card");
    }

    diag_heap("USB");
    net_start(&s_set, false);                    /* after USB: Wi-Fi never delays or blocks the disk; off by default */
    diag_heap("net");
    refresh_start(&s_set);                       /* watches the SD card from here on */
    diag_heap("refresh");
    applink_start();                             /* the app protocol task, then its transports */
    ble_link_start();
    diag_heap("BLE");
    wifi_link_start();
    diag_heap("Wi-Fi link");
    button_start(&s_set);                        /* only after boot: GPIO0 low at power-on means ROM download mode */
    lcd_ui_ready();                              /* after refresh_start() and net_start(): the display samples both from here */
    stack_mark("at the end of boot");            /* review-3 M1: the deepest boot path is the mount's recovery */
}
