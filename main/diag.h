#pragma once
/* A few lines of "what failed last", kept in RAM so a stick without a serial cable can say it (INFO's spare text
 * field, card_prep_services). Header only: the ring is a weak global, so every file that notes into it shares one, on
 * the device and in the host tests, with nothing to add to a build. Notes come from the refresh task, the protocol
 * task and the SD lock holders; a torn read costs a wrong character, never more.
 *
 * Sources (src, code):
 *   I 1 card status (CMD13) failed at a mount    I 2 journal replay failed at a mount
 *   M n f_mount of the volume failed (FRESULT n) N n the second re-mount try failed
 *   R n / W n  a sector read / write failed (esp_err n)
 *   F n  a FatFs call under fsio failed (FRESULT n; not "exists" or "no file")
 *   C n  fs_claim refused (fsops code)           U n  fs_upload_begin failed (fsops code)
 *   Y n  fc_recover failed in fc_begin            K n  make_room failed in fc_begin
 *   G n  the disk gate refused a detach (dg_result) X 0  the re-mount at the detach failed
 *   A n  the re-mount at the re-attach failed (esp_err)
 *   B n  NimBLE init (1) or the GATT table (2) failed at boot: the app link is off;  V n  advertising failed (NimBLE rc)
 *   O n  an allocation of n bytes failed
 *   Z n  Wi-Fi stack start failed: Z1xx netif/event loop, Z2xx driver init (esp_err low byte), Z3xx driver start, Z400 too little heap left
 *   h<free>/<largest>/<lowest>  always last: internal heap now, in KiB, and the lowest free since boot */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

#define DIAG_N 6
typedef struct { char src[DIAG_N]; int16_t code[DIAG_N]; uint8_t n; uint16_t free_kb, big_kb, min_kb; } diag_t;
extern diag_t g_diag;
__attribute__((weak)) diag_t g_diag;

static inline void diag_note(char src, int code) {
    diag_t *d = &g_diag;

    if (d->n && d->src[d->n - 1] == src && d->code[d->n - 1] == (int16_t)code) return;   /* a repeat adds nothing */
    if (d->n == DIAG_N) {
        memmove(d->src, d->src + 1, DIAG_N - 1);
        memmove(d->code, d->code + 1, (DIAG_N - 1) * sizeof d->code[0]);
        d->n--;
    }
    d->src[d->n] = src;
    d->code[d->n] = (int16_t)code;
    d->n++;
}
/* After a subsystem started: the internal heap (free KiB / largest block KiB) is logged and kept for the diag text,
 * so a boot that ran short names the step that took the memory. Nothing on the host. */
#ifdef ESP_PLATFORM
#include "esp_log.h"
static inline void diag_heap_read(void) {
    diag_t *d = &g_diag;
    d->free_kb = (uint16_t)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >> 10);
    d->big_kb = (uint16_t)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >> 10);
    d->min_kb = (uint16_t)(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >> 10);
}
static inline void diag_heap(const char *what) {
    diag_t *d = &g_diag;
    diag_heap_read();
    ESP_LOGI("heap", "after %s: %u KiB free, largest block %u KiB", what, (unsigned)d->free_kb, (unsigned)d->big_kb);
}
#else
static inline void diag_heap_read(void) {}                  /* host tests set g_diag.free_kb/big_kb/min_kb themselves */
static inline void diag_heap(const char *what) { (void)what; }
#endif
/* An allocation of `size` bytes failed: 'O' with the size in bytes (capped), and the heap as it is now (see diag_format). */
static inline void diag_oom(size_t size) { diag_note('O', size > 32767 ? 32767 : (int)size); }
/* "d:M7 I1 F3" oldest first; empty when nothing failed since boot. */
static inline void diag_format(char *out, size_t sz) {
    const diag_t *d = &g_diag;
    size_t k = 0;
    if (sz) out[0] = 0;
    diag_heap_read();
    if ((!d->n && !d->free_kb && !d->big_kb) || sz < 4) return;
    k += (size_t)snprintf(out + k, sz - k, "d:");
    for (uint8_t i = 0; i < d->n && k + 8 + 14 < sz; i++)
        k += (size_t)snprintf(out + k, sz - k, "%s%c%d", i ? " " : "", d->src[i], (int)d->code[i]);
    /* always the heap, read now: free KiB / largest free block KiB / lowest free since boot (internal RAM; nothing on the host
     * unless a test sets it). Failure letters come first. */
    if (d->free_kb || d->big_kb)
        snprintf(out + k, sz - k, "%sh%u/%u/%u", d->n ? " " : "", (unsigned)d->free_kb, (unsigned)d->big_kb, (unsigned)d->min_kb);
}
