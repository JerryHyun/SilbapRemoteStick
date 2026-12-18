#pragma once
#include <stdbool.h>
#include "esp_err.h"
esp_err_t usb_setup_init(void);   /* after tinyusb_driver_install (usb_msc_start) */
void usb_setup_shape(bool cdc);   /* the enumerated shape changed (usb_msc.c, VBUS down): false ends the USB link */
