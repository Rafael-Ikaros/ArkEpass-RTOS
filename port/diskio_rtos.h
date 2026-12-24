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

typedef struct {
    uint32_t read_err;
    uint32_t write_err;
    uint32_t sync_err;
    uint32_t trim_err;
    int32_t  last_dhara_err;
    uint32_t last_op;
    uint32_t last_sector;
} diskio_nand_stats_t;

void diskio_rtos_bind_sd(const diskio_sd_ops_t *sd_ops);
void diskio_rtos_bind_nand(nand_dhara_dev_t *nand_dev);
void diskio_rtos_get_nand_stats(diskio_nand_stats_t *out);
void diskio_rtos_reset_nand_stats(void);
