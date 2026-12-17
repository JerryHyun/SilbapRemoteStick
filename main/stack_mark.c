#include "stack_mark.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define SLOTS 8
static struct { TaskHandle_t t; UBaseType_t low; } s_seen[SLOTS];
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

void stack_mark(const char *where) {
    TaskHandle_t me = xTaskGetCurrentTaskHandle();
    UBaseType_t now = uxTaskGetStackHighWaterMark(NULL);   /* bytes on ESP-IDF (StackType_t is uint8_t) */
    bool lower = false;
    taskENTER_CRITICAL(&s_mux);
    int i = 0;
    while (i < SLOTS && s_seen[i].t && s_seen[i].t != me) i++;
    if (i < SLOTS) {
        if (!s_seen[i].t) { s_seen[i].t = me; s_seen[i].low = now + 1; }
        if (now < s_seen[i].low) { s_seen[i].low = now; lower = true; }
    }
    taskEXIT_CRITICAL(&s_mux);
    if (lower) ESP_LOGI("stack", "%s %s: %u B never used (lowest so far)", pcTaskGetName(NULL), where, (unsigned)now);
}
