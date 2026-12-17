#pragma once
#include "esp_err.h"
#include "sdkconfig.h"
#if CONFIG_SILBAP_USB_SETUP
esp_err_t usb_setup_init(void);   /* after tinyusb_driver_install (usb_msc_start) */
#endif
