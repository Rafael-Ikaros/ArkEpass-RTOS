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

typedef struct {
    uint32_t read_ok;
    uint32_t prog_ok;
    uint32_t erase_ok;
    uint32_t wait_late_ok;
    uint32_t err_spi_xfer;
    uint32_t err_wait_tmo;
    uint32_t err_ecc_uncor;
    uint32_t err_erase_fail;
    uint32_t err_prog_fail;
    uint32_t ecc_corrected;
    int32_t  last_err_rc;
    uint32_t last_err_op;
    uint32_t last_err_page;
    uint8_t  last_err_st;
    uint32_t spi_hz;
} spinand_stats_t;

int bsp_spinand_init(bool read_only);
bool bsp_spinand_is_present(void);
bool bsp_spinand_is_read_only(void);
void bsp_spinand_set_read_only(bool ro);
void bsp_spinand_set_speed(uint32_t speed_hz);
const spinand_info_t *bsp_spinand_get_info(void);
bool bsp_spinand_get_unique_id(uint8_t out_uid[16]);
void bsp_spinand_get_stats(spinand_stats_t *out);
void bsp_spinand_reset_stats(void);

int bsp_spinand_read_page(uint32_t page, uint32_t col, void *buf, size_t len, uint8_t *ecc_status);
int bsp_spinand_read_oob(uint32_t page, uint32_t col, void *buf, size_t len);
int bsp_spinand_is_bad_block(uint32_t block);
int bsp_spinand_get_bad_block_count(void);
int bsp_spinand_erase_block(uint32_t block);
int bsp_spinand_program_page(uint32_t page, uint32_t col, const void *buf, size_t len);
int bsp_spinand_mark_bad_block(uint32_t block);
