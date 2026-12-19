#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "nand_dhara.h"

/* 10 MiB Virtual USB Rescue Disk ("EPASS-BOOT") placed safely at 0x81300000..0x81D00000
 * (works identically on 32 MiB F1C100s and 64 MiB F1C200s!) */
#define BL_RAMDISK_BASE_ADDR    0x81300000UL
#define BL_RAMDISK_SECTOR_SIZE  512U
#define BL_RAMDISK_SECTOR_COUNT (20480U) /* 10 MiB */

void     bl_diskio_bind_nand(nand_dhara_dev_t *dev);
uint8_t *bl_diskio_ramdisk_ptr(void);
void     bl_diskio_ramdisk_clear(void);
