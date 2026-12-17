#pragma once
/* host-test stub for test_card_prep: the card as card_prep.c reads it (size) and the sector calls */
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"
typedef struct sdmmc_card { struct { int capacity; int sector_size; } csd; } sdmmc_card_t;
esp_err_t sdmmc_read_sectors(sdmmc_card_t *card, void *dst, uint32_t start, size_t n);
esp_err_t sdmmc_write_sectors(sdmmc_card_t *card, const void *src, uint32_t start, size_t n);
