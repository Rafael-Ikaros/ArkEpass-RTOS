#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "dhara/map.h"
#include "dhara/nand.h"

typedef struct {
    uint32_t page_size;
    uint32_t pages_per_block;
    uint32_t start_block;
    uint32_t num_blocks;
    bool     read_only;
    int  (*is_bad)(void *ctx, uint32_t phys_block);
    void (*mark_bad)(void *ctx, uint32_t phys_block);
    int  (*erase)(void *ctx, uint32_t phys_block);
    int  (*prog)(void *ctx, uint32_t phys_page, const uint8_t *data);
    int  (*read)(void *ctx, uint32_t phys_page, size_t offset, size_t len, uint8_t *data);
    void *ctx;
} nand_raw_ops_t;

typedef struct {
    struct dhara_nand nand;   /* Must be first member */
    struct dhara_map  map;
    nand_raw_ops_t    ops;
    uint8_t          *page_buf;
    bool              initialized;
    bool              resumed;
} nand_dhara_dev_t;

int  nand_dhara_init(nand_dhara_dev_t *dev, const nand_raw_ops_t *ops, uint8_t gc_ratio);
void nand_dhara_deinit(nand_dhara_dev_t *dev);
int  nand_dhara_read_sector(nand_dhara_dev_t *dev, uint32_t sector, uint8_t *buf, dhara_error_t *err);
int  nand_dhara_write_sector(nand_dhara_dev_t *dev, uint32_t sector, const uint8_t *buf, dhara_error_t *err);
int  nand_dhara_trim_sector(nand_dhara_dev_t *dev, uint32_t sector, dhara_error_t *err);
int  nand_dhara_sync(nand_dhara_dev_t *dev, dhara_error_t *err);
uint32_t nand_dhara_capacity_sectors(const nand_dhara_dev_t *dev);
