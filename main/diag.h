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
 *   A n  the re-mount at the re-attach failed (esp_err) */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define DIAG_N 6
typedef struct { char src[DIAG_N]; int16_t code[DIAG_N]; uint8_t n; } diag_t;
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
/* "d:M7 I1 F3" oldest first; empty when nothing failed since boot. */
static inline void diag_format(char *out, size_t sz) {
    const diag_t *d = &g_diag;
    size_t k = 0;
    if (sz) out[0] = 0;
    if (!d->n || sz < 4) return;
    k += (size_t)snprintf(out + k, sz - k, "d:");
    for (uint8_t i = 0; i < d->n && k + 8 < sz; i++)
        k += (size_t)snprintf(out + k, sz - k, "%s%c%d", i ? " " : "", d->src[i], (int)d->code[i]);
}
