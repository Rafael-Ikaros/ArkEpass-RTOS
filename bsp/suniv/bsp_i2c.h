#ifndef BSP_I2C_H
#define BSP_I2C_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Allwinner F1C200s TWI0 on PD0 (SCK, mux 3) / PD12 (SDA, mux 3) */
void bsp_i2c0_init(uint32_t bus_hz);
int  bsp_i2c0_read(uint8_t addr7, uint8_t *buf, size_t len);
int  bsp_i2c0_write(uint8_t addr7, const uint8_t *buf, size_t len);
int  bsp_i2c0_write_read(uint8_t addr7, const uint8_t *tx, size_t tx_len,
                         uint8_t *rx, size_t rx_len);

/* CardKB (I2C 0x5F) helper: returns 0 if no key / absent, else key code */
bool    bsp_cardkb_probe(void);
uint8_t bsp_cardkb_read_key(void);

#ifdef __cplusplus
}
#endif

#endif /* BSP_I2C_H */
