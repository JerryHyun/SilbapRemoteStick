/* Host build of ESP-IDF's FatFs (components/fatfs/src/ff.c) for the power-cut and card-format tests: the FatFs
 * options of this project's sdkconfig (CONFIG_FATFS_*), so the host runs the same FatFs configuration as the stick. */
#pragma once
#define CONFIG_FATFS_VOLUME_COUNT 2
#define CONFIG_FATFS_LFN_HEAP 1
#define CONFIG_FATFS_MAX_LFN 255
#define CONFIG_FATFS_CODEPAGE 437
#define CONFIG_FATFS_API_ENCODING_UTF_8 1
#define CONFIG_FATFS_FS_LOCK 0
#define CONFIG_FATFS_TIMEOUT_MS 10000
#define CONFIG_FATFS_PER_FILE_CACHE 1
#define CONFIG_FATFS_USE_STRFUNC_NONE 1
#define CONFIG_FATFS_USE_FASTSEEK 0
#define CONFIG_FATFS_USE_LABEL 1
#define CONFIG_FATFS_USE_DYN_BUFFERS 0
#define CONFIG_FATFS_DONT_TRUST_FREE_CLUSTER_CNT 0
#define CONFIG_FATFS_DONT_TRUST_LAST_ALLOC 0
#define CONFIG_WL_SECTOR_SIZE 4096
