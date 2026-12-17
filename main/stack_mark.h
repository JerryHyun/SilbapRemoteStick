#pragma once
/* The device-side check of tools/stack_gate.py (review-3 M1): logs the calling task's stack high-water mark (the
 * bytes of its stack never used so far) when it reaches a new low, with the place it was measured. On the serial
 * log: "I (..) stack: applink after a command: 3312 B never used (lowest so far)". Cheap: one FreeRTOS call. */
void stack_mark(const char *where);
