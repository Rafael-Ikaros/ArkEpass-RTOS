#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void bsp_spi0_init(uint32_t speed_hz);
void bsp_spi0_set_speed(uint32_t speed_hz);
void bsp_spi0_cs(bool asserted);
int bsp_spi0_xfer(const void *tx, void *rx, size_t len);
int bsp_spi0_cmd_read(const uint8_t *cmd, size_t cmd_len, uint8_t *rx, size_t rx_len);
int bsp_spi0_cmd_read_dual(const uint8_t *cmd, size_t cmd_len, uint8_t *rx, size_t rx_len);
int bsp_spi0_cmd_write(const uint8_t *cmd, size_t cmd_len, const uint8_t *tx, size_t tx_len);
