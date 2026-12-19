#pragma once

#include <stdbool.h>
#include "nand_dhara.h"

#define DISK_PDRV_SD    0U
#define DISK_PDRV_NAND  1U

typedef struct {
    int  (*read_blocks)(uint32_t lba, uint32_t count, void *dst);
    int  (*write_blocks)(uint32_t lba, uint32_t count, const void *src);
    bool (*is_present)(void);
    uint32_t (*sector_count)(void);
} diskio_sd_ops_t;

void diskio_rtos_bind_sd(const diskio_sd_ops_t *sd_ops);
void diskio_rtos_bind_nand(nand_dhara_dev_t *nand_dev);
