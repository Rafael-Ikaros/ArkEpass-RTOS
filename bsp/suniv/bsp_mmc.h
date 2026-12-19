#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool     present;
    bool     high_capacity;  /* SDHC/SDXC (block-addressed) vs SDSC (byte-addressed) */
    bool     sd_v2;
    uint32_t rca;
    uint32_t clock_hz;
    uint32_t bus_width;
    uint64_t capacity_bytes;
    uint32_t sector_count;   /* 512-byte sectors */
    uint32_t ocr;
    uint32_t cid[4];
    uint32_t csd[4];
} mmc_card_info_t;

int bsp_mmc_init(void);
bool bsp_mmc_is_present(void);
const mmc_card_info_t *bsp_mmc_get_info(void);
int bsp_mmc_read_blocks(uint32_t lba, uint32_t count, void *dst);
int bsp_mmc_write_blocks(uint32_t lba, uint32_t count, const void *src);
