#pragma once
#include "FreeRTOS.h"
typedef struct ft_task *TaskHandle_t;
typedef void (*TaskFunction_t)(void *);
BaseType_t xTaskCreatePinnedToCore(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, int prio,
                                   TaskHandle_t *out, int core);
TaskHandle_t xTaskGetCurrentTaskHandle(void);
/* Test hook: the notification wakes the refresh task, which the test runs inline (excl_serve) before this returns. */
BaseType_t xTaskNotifyGive(TaskHandle_t t);
uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t ticks);
void vTaskDelay(TickType_t ticks);
