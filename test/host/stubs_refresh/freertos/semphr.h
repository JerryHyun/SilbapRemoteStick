#pragma once
#include "FreeRTOS.h"
/* Counting stand-in for a binary semaphore. Take on an empty one would block forever on the target: here it is
 * recorded (ft_sem_starved) and returns, so a missing Give fails the test instead of hanging it. */
typedef struct ft_sem *SemaphoreHandle_t;
SemaphoreHandle_t xSemaphoreCreateBinary(void);
BaseType_t xSemaphoreGive(SemaphoreHandle_t s);
BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t ticks);
