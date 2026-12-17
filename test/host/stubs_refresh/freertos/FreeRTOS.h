#pragma once
#include <stdint.h>
#include <stddef.h>
/* host-test stub: no scheduler. The "refresh task" is never started; the test calls its serve step directly. */
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(m) ((void)(m))
#define portEXIT_CRITICAL(m) ((void)(m))
#define pdMS_TO_TICKS(ms) ((uint32_t)(ms))
#define pdTRUE 1
#define portMAX_DELAY 0xffffffffu
typedef int BaseType_t;
typedef uint32_t TickType_t;
