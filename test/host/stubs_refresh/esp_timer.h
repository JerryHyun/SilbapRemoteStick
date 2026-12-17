#pragma once
#include <stdint.h>
/* host-test stub: a virtual clock the test owns (vTaskDelay advances it) */
int64_t esp_timer_get_time(void);
