/*
 * lcd_ui.c - the display and LED task.  See lcd_ui.h.
 *
 * One loop, every LCD_UI_TICK_MS: gather the inputs (what other tasks pushed + the card and Wi-Fi it samples
 * itself), ask lcd_scene.c for the scene, draw it when it looks different, set the LED and the backlight from the
 * same scene.  The panel has no frame buffer, so a scene is rendered band by band (BAND_ROWS panel rows at a time)
 * from one static 6.4 KB buffer by the pure renderer, and lcd.c only blits what it gets.
 */
#include "lcd_ui.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "applink_dev.h"
#include "card_prep.h"
#include "lcd.h"
#include "lcd_render.h"
#include "led.h"
#include "netif.h"
#include "refresh.h"
#include "sdcard.h"
#include "settings.h"
#include "stick_id.h"

static const char *TAG = "lcd_ui";

#define LCD_UI_TICK_MS  50u      /* LED blinks and the hold ring are read at this rate */
#define BAND_ROWS       20       /* 160 x 20 x 2 bytes = 6.4 KB of render buffer */
#define BOOT_MAX_MS     3000u    /* the logo stays at most this long if the system never reports in */
#define BOOT_MIN_MS     800u     /* and at least this long, so it does not flash by */
#define RSSI_MS         2000u    /* the Wi-Fi bars: one signal read every 2 s while online */
#define FREE_MS         10000u   /* the free space: one try every 10 s (FatFs keeps it current through its writes) */

/* What other tasks pushed, guarded by the critical section; everything else is the task's own. */
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static struct {
    lcd_link_t link;
    uint8_t busy, error;
    bool read_only, release_prompt;
    bool btn_down;
    uint32_t btn_since;                 /* ms clock when the press began (0 = not down) */
    bool ready;
} s_ext;

static lcd_state_t s_state;             /* the selector's memory; also written by lcd_ui_short_press / lcd_ui_event */
static lcd_in_t s_last_in;              /* the inputs of the last pass: a short press needs them */
static TaskHandle_t s_task;
static bool s_started;
static uint16_t s_band[BAND_ROWS * LCD_PANEL_W];

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

void lcd_ui_set_link(const lcd_link_t *l) {
    if (!l) return;
    portENTER_CRITICAL(&s_mux);
    s_ext.link = *l;
    portEXIT_CRITICAL(&s_mux);
}
void lcd_ui_set_busy(uint8_t busy) { portENTER_CRITICAL(&s_mux); s_ext.busy = busy; portEXIT_CRITICAL(&s_mux); }
void lcd_ui_set_card_read_only(bool ro) { portENTER_CRITICAL(&s_mux); s_ext.read_only = ro; portEXIT_CRITICAL(&s_mux); }
void lcd_ui_set_error(uint8_t code) { portENTER_CRITICAL(&s_mux); s_ext.error = code; portEXIT_CRITICAL(&s_mux); }
void lcd_ui_set_release_prompt(bool on) { portENTER_CRITICAL(&s_mux); s_ext.release_prompt = on; portEXIT_CRITICAL(&s_mux); }
void lcd_ui_ready(void) { portENTER_CRITICAL(&s_mux); s_ext.ready = true; portEXIT_CRITICAL(&s_mux); }

void lcd_ui_event(lcd_event_t ev) {
    portENTER_CRITICAL(&s_mux);
    ls_event(&s_state, ev, now_ms());
    portEXIT_CRITICAL(&s_mux);
}

void lcd_ui_button(bool down, uint32_t held_ms) {
    portENTER_CRITICAL(&s_mux);
    s_ext.btn_down = down;
    s_ext.btn_since = down ? held_ms : 0;       /* the hold duration so far, taken as given by the button task */
    portEXIT_CRITICAL(&s_mux);
}

ls_action_t lcd_ui_short_press(void) {
    ls_action_t a;
    uint8_t rot;
    portENTER_CRITICAL(&s_mux);
    a = ls_short_press(&s_state, &s_last_in, now_ms());
    rot = s_state.rot;
    portEXIT_CRITICAL(&s_mux);
    if (a == LS_ACT_ROTATE) {
        esp_err_t e = settings_save_rotation(rot);          /* the button task, not the display task: a flash write */
        if (e != ESP_OK) ESP_LOGW(TAG, "rotation not saved: %s", esp_err_to_name(e));
    }
    if (a != LS_ACT_NONE && s_task) xTaskNotifyGive(s_task);
    return a;
}

/* ---- the task ---- */

typedef struct {
    bool missing;                 /* refresh_status().sd_ok has been false ... */
    uint32_t missing_since_ms;    /* ... since this ms */
    int card_state;               /* the raw card's class, read only while the card is missing */
    uint32_t class_ms;
    char id[STICK_ID_LEN + 1];    /* read once: stick_id_get() hashes the MAC on its first call */
    uint32_t rssi_ms;             /* the Wi-Fi signal: read every RSSI_MS while online (an IDF call, no traffic) */
    int8_t rssi;
    uint32_t free_ms;             /* the free space: tried every FREE_MS without waiting for the SD lock ... */
    bool free_known;              /* ... the last answer kept when the lock was busy */
    uint64_t free_bytes;
} sample_t;

static void gather(lcd_in_t *in, sample_t *sm, uint32_t now) {
    memset(in, 0, sizeof *in);
    memcpy(in->id, sm->id, sizeof in->id);

    lcd_link_t link;
    bool ready, down;
    uint32_t held;
    portENTER_CRITICAL(&s_mux);
    link = s_ext.link;
    in->busy = s_ext.busy;
    in->fw_error = s_ext.error;
    in->release_prompt = s_ext.release_prompt;
    ready = s_ext.ready;
    down = s_ext.btn_down;
    held = s_ext.btn_since;
    bool ro = s_ext.read_only;
    portEXIT_CRITICAL(&s_mux);

    in->btn_down = down;
    in->btn_ms = held;
    in->pair = link.pair;
    in->pair_secs = link.pair_secs;
    in->passkey = link.passkey;
    in->code_secs = link.code_secs;
    in->identify = link.identify;
    in->apps = link.apps;
    in->receiving = link.receiving;
    in->percent = link.percent;
    in->bonds = link.bonds;
    memcpy(in->rx_name, link.rx_path, sizeof in->rx_name);
    in->rx_name[sizeof in->rx_name - 1] = 0;
    in->rx_have = link.rx_have;
    in->rx_size = link.rx_size;
    in->prep_profile = -1;

    /* The boot logo: until the system has reported in (and for at least BOOT_MIN_MS), at most BOOT_MAX_MS. */
    refresh_status_t rs;
    memset(&rs, 0, sizeof rs);
    if (ready) refresh_status(&rs);
    in->booting = now < BOOT_MAX_MS && (now < BOOT_MIN_MS || !ready || !rs.started);

    /* The card.  Before the watcher publishes its first status the struct is zeroed: read that as "present". */
    bool sd_ok = !rs.started || rs.sd_ok;
    if (sd_ok) {
        sm->missing = false;
        sm->card_state = 0;
    } else if (!sm->missing) {
        sm->missing = true;
        sm->missing_since_ms = now;
    }
    uint32_t missing_ms = sm->missing ? now - sm->missing_since_ms : 0;
    if (!sd_ok && missing_ms >= LS_CARD_HOLD_MS && (sm->class_ms == 0 || now - sm->class_ms > 5000u)) {
        sm->class_ms = now ? now : 1;
        sm->card_state = applink_dev_card_state();          /* the last classification: the refresh task makes it */
    }
    in->card = ls_card_class(sd_ok, !rs.started || rs.fs_ok, missing_ms, sm->card_state, ro);
    in->card_kind = (uint8_t)sm->card_state;

    /* The idle face's card line: the refresh task's own count (never a walk from here) and the free space FatFs
     * already knows.  Unknown stays unknown: no number rather than 0. */
    in->files_known = rs.started && rs.fs_ok && (rs.files || rs.dirs || rs.partial);
    in->files_more = rs.partial || rs.files + rs.dirs >= CNT_MAX_ENTRIES;
    in->files = rs.files;
    if (!rs.started || !rs.sd_ok || !rs.fs_ok) sm->free_known = false;
    else if (ready && (sm->free_ms == 0 || now - sm->free_ms >= FREE_MS)) {
        uint64_t fb;
        if (sdcard_free_try(&fb)) { sm->free_known = true; sm->free_bytes = fb; sm->free_ms = now ? now : 1; }
    }
    in->free_known = sm->free_known;
    in->free_bytes = sm->free_bytes;

    if (ready) {
        net_state_t ns = net_state();
        in->wifi = ns == NET_CONNECTING ? LS_WIFI_CONNECTING : ns == NET_ONLINE ? LS_WIFI_ONLINE : LS_WIFI_OFF;
        if (ns != NET_ONLINE) sm->rssi = 0;
        else if (sm->rssi_ms == 0 || now - sm->rssi_ms >= RSSI_MS) { sm->rssi_ms = now ? now : 1; sm->rssi = (int8_t)net_rssi(); }
        in->rssi = sm->rssi;
        if (ns != NET_OFF) net_ssid(in->ssid, sizeof in->ssid);
        in->card_bytes = in->card == LS_CARD_OK ? 0 : card_prep_card_bytes();
        in->prep_profile = (int8_t)card_prep_profile_running();
    }
}

static void present(const lcd_scene_t *sc, uint32_t now) {
    for (int row = 0; row < LCD_PANEL_H; row += BAND_ROWS) {
        lcd_render_band(sc, now, s_band, row, BAND_ROWS);
        lcd_present_band(row, BAND_ROWS, s_band);
    }
}

static void lcd_ui_task(void *arg) {
    (void)arg;
    sample_t sm;
    memset(&sm, 0, sizeof sm);
    stick_id_get(sm.id, NULL);                  /* the ID only: the LCD draws it in one colour on every stick */
    lcd_scene_t shown;
    memset(&shown, 0, sizeof shown);
    bool have_shown = false;
    uint32_t led_rgb = 0xFFFFFFFFu;             /* force the first LED write */

    for (;;) {
        uint32_t now = now_ms();
        lcd_in_t in;
        gather(&in, &sm, now);

        lcd_scene_t sc;
        portENTER_CRITICAL(&s_mux);
        s_last_in = in;
        sc = ls_select(&s_state, &in, now);
        int bl = ls_backlight(&s_state, now);
        portEXIT_CRITICAL(&s_mux);

        if (!have_shown || lcd_render_differs(&shown, &sc)) {
            present(&sc, now);
            shown = sc;
            have_shown = true;
        }
        lcd_set_backlight(bl);

        uint32_t rgb = ls_led(&sc, now);        /* the LED is a function of the same scene */
        if (rgb != led_rgb) {
            led_rgb = rgb;
            led_set((uint8_t)(rgb >> 16), (uint8_t)(rgb >> 8), (uint8_t)rgb);
        }

        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(LCD_UI_TICK_MS));
    }
}

void lcd_ui_start(void) {
    if (s_started) return;
    uint8_t rot = 0;
    if (settings_load_rotation(&rot) != ESP_OK) rot = 0;
    ls_init(&s_state, rot);
    if (xTaskCreatePinnedToCore(lcd_ui_task, "lcd_ui", 5120, NULL, 3, &s_task, 0) != pdPASS) {
        ESP_LOGE(TAG, "task creation failed");
        return;
    }
    s_started = true;
}
