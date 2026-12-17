#pragma once
/* The one way the firmware restarts itself. GPIO0 (the BOOT button) is a strapping pin: restarting while it is held
 * can land the chip in ROM download mode (dark LCD, no disk). safe_restart() therefore shows a release prompt on the
 * LCD while the button is down and restarts only after restart_gate says it has been up long enough
 * (RG_RELEASE_STABLE_MS). Never returns. Call it from a task (it polls with vTaskDelay), never from an ISR or a
 * TinyUSB callback. why is logged, never shown. Do not call esp_restart() anywhere else. */
void safe_restart(const char *why) __attribute__((noreturn));
