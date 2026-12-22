#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool     initialized;
    uint16_t rca;
    uint16_t vendor_id;
    uint16_t device_id;
    uint8_t  num_funcs;
    uint8_t  bus_width;
    uint16_t block_size;
    uint32_t clock_hz;
    uint32_t ocr;
    uint32_t irq_count;
    /* Low-level diagnostic snapshot for Telnet/CLI */
    uint8_t  last_cmd;
    int8_t   last_err;
    uint32_t last_rint;
    uint32_t last_status;
    uint32_t last_resp0;
    uint32_t ccu_clk;
    uint32_t pe_cfg0;
    uint32_t pe_dat_pre;
    uint32_t pe_dat;
    uint32_t pf_cfg0;
} bsp_sdio_info_t;

typedef void (*bsp_sdio_irq_cb_t)(void *arg);

/* Power/reset XR819 via PE2 (active-low + 50ms post-power-on delay) and
 * enumerate SDIO Function 1 on suniv MMC0 (PF0..PF5). */
int  bsp_sdio_init(void);
void bsp_sdio_deinit(void);
void bsp_sdio_hw_reset(void);
void bsp_sdio_get_info(bsp_sdio_info_t *out);

/* Bus clock & block size control */
int  bsp_sdio_set_clock(uint32_t hz);
int  bsp_sdio_set_block_size(uint8_t func, uint16_t blksz);
size_t bsp_sdio_align_len(size_t len);

/* Thread-safe host bus locking */
void bsp_sdio_lock(void);
void bsp_sdio_unlock(void);

/* Out-of-band host wakeup interrupt on PE3 (rising edge, SUNIV_IRQ_PIOE=39) */
int  bsp_sdio_enable_wirq(bsp_sdio_irq_cb_t cb, void *arg);
void bsp_sdio_disable_wirq(void);

/* SDIO CMD52 (IO_RW_DIRECT) and CMD53 (IO_RW_EXTENDED) */
int  bsp_sdio_cmd52_read(uint8_t func, uint32_t addr, uint8_t *val);
int  bsp_sdio_cmd52_write(uint8_t func, uint32_t addr, uint8_t val);
int  bsp_sdio_cmd53_read(uint8_t func, uint32_t addr, bool incr_addr, void *buf, size_t len);
int  bsp_sdio_cmd53_write(uint8_t func, uint32_t addr, bool incr_addr, const void *buf, size_t len);

#ifdef __cplusplus
}
#endif
