#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t  id[4];
    uint8_t  id_len;
    const char *name;
    uint32_t page_size;
    uint32_t oob_size;
    uint32_t pages_per_block;
    uint32_t num_blocks;
    uint32_t blocks_per_die;
    bool     has_die_select;
    bool     is_macronix;
} spinand_info_t;

int bsp_spinand_init(bool read_only);
bool bsp_spinand_is_present(void);
bool bsp_spinand_is_read_only(void);
void bsp_spinand_set_read_only(bool ro);
const spinand_info_t *bsp_spinand_get_info(void);

int bsp_spinand_read_page(uint32_t page, uint32_t col, void *buf, size_t len, uint8_t *ecc_status);
int bsp_spinand_read_oob(uint32_t page, uint32_t col, void *buf, size_t len);
int bsp_spinand_is_bad_block(uint32_t block);
int bsp_spinand_erase_block(uint32_t block);
int bsp_spinand_program_page(uint32_t page, uint32_t col, const void *buf, size_t len);
int bsp_spinand_mark_bad_block(uint32_t block);
