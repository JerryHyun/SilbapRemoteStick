#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "partition_card.h"
typedef enum { MSC_NO_MEDIUM, MSC_BUSY, MSC_READY } msc_state_t;
esp_err_t usb_msc_start(bool cdc);   /* cdc: boot straight into the composite shape (a stick with no bonds: its window is open) */
void      usb_msc_set_state(msc_state_t s);   /* state only: the volume is set by usb_msc_set_volume */
/* The sector window the host sees, copied out of v (valid until the next sdcard_unmount). NULL, or a volume with
 * zero sectors, means there is nothing to serve: the callbacks answer NOT READY. Call it after a successful
 * sdcard_mount() and before usb_msc_set_state(MSC_READY). */
void      usb_msc_set_volume(const card_vol_t *v);
uint32_t  usb_msc_last_read_ms(void);         /* esp_timer ms of the last READ10 */
uint32_t  usb_msc_read_burst_start_ms(void);  /* start of the current run of READ10s (disk_gate dg_reads_t) */
void      usb_msc_watch_lba(uint32_t lba);    /* READ_TEST: stamp READ10s at or past this volume LBA from now */
uint32_t  usb_msc_deep_read_ms(void);         /* the last such READ10 (0 = none since usb_msc_watch_lba) */
uint32_t  usb_msc_last_write_ms(void);        /* esp_timer ms of the last WRITE10 */
/* True when the host ejected the disk (START STOP UNIT LoEj=1 Start=0) or ALLOWed removal after PREVENTing it, and
 * has not written or re-enumerated since: the disk gate treats it as "the host let go" (disk_gate.h). */
bool      usb_msc_host_released(void);
/* Drop/restore the controller's VBUS view so the host sees a real unplug and re-reads the directory
 * (see usb_msc.c). Releasing D+ alone, the old tud_disconnect() approach, is debounced away by some host
 * stacks and they never re-read. The caller must wait >= RP_REPLUG_MIN_MS between off and on. */
void      usb_msc_vbus(bool on);
/* The device has two shapes (usb_msc.c): mass storage only, and mass storage + the CDC setup channel. The shape
 * is chosen where the bus is down: set the one wanted, then the next VBUS-off cycle brings it back. */
bool      usb_msc_set_shape(bool cdc);        /* returns the shape that will really be shown */
bool      usb_msc_cdc_on(void);               /* the shape the host was last shown */
/* A different medium is being served (card swapped, or the slot was empty): the next host command gets UNIT
 * ATTENTION 06/28/00 once (disk_gate.h dg_media_gate). */
void      usb_msc_media_changed(void);
