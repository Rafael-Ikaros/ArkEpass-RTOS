#include "bsp_sdio.h"

#include <stdio.h>
#include <string.h>

#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"

#include "bsp_ccu.h"
#include "bsp_intc.h"
#include "bsp_timer.h"
#include "suniv_regs.h"

/* CCU registers */
#define CCU_BUS_CLK_GATING0     (SUNIV_CCU_BASE + 0x060UL)
#define CCU_BUS_CLK_GATING2     (SUNIV_CCU_BASE + 0x068UL)
#define CCU_MMC0_CLK_REG        (SUNIV_CCU_BASE + 0x088UL)
#define CCU_BUS_SOFT_RST0       (SUNIV_CCU_BASE + 0x2C0UL)

/* Port E (index 4): base = PIO + 4 * 0x24 = PIO + 0x90 */
#define PIO_PE_CFG0             (SUNIV_PIO_BASE + 0x90UL + 0x00UL)
#define PIO_PE_DAT              (SUNIV_PIO_BASE + 0x90UL + 0x10UL)
#define PIO_PE_PUL0             (SUNIV_PIO_BASE + 0x90UL + 0x1CUL)

/* Port E External Interrupt registers (suniv PIO EINT bank E) */
#define PIO_PE_INT_CFG0         (SUNIV_PIO_BASE + 0x220UL)
#define PIO_PE_INT_CTL          (SUNIV_PIO_BASE + 0x230UL)
#define PIO_PE_INT_STA          (SUNIV_PIO_BASE + 0x234UL)
#define PIO_PE_INT_DEB          (SUNIV_PIO_BASE + 0x238UL)

/* Port F (index 5): base = PIO + 5 * 0x24 = PIO + 0xB4 */
#define PIO_PF_CFG0             (SUNIV_PIO_BASE + 0xB4UL + 0x00UL)
#define PIO_PF_DRV0             (SUNIV_PIO_BASE + 0xB4UL + 0x14UL)
#define PIO_PF_PUL0             (SUNIV_PIO_BASE + 0xB4UL + 0x1CUL)

/* Suniv MMC0 registers (sun6i-gen FIFO @ 0x200) */
#define MMC_GCTRL               (SUNIV_MMC0_BASE + 0x00UL)
#define MMC_CLKCR               (SUNIV_MMC0_BASE + 0x04UL)
#define MMC_TIMEOUT             (SUNIV_MMC0_BASE + 0x08UL)
#define MMC_WIDTH               (SUNIV_MMC0_BASE + 0x0CUL)
#define MMC_BLKSZ               (SUNIV_MMC0_BASE + 0x10UL)
#define MMC_BYTECNT             (SUNIV_MMC0_BASE + 0x14UL)
#define MMC_CMD                 (SUNIV_MMC0_BASE + 0x18UL)
#define MMC_ARG                 (SUNIV_MMC0_BASE + 0x1CUL)
#define MMC_RESP0               (SUNIV_MMC0_BASE + 0x20UL)
#define MMC_IMASK               (SUNIV_MMC0_BASE + 0x30UL)
#define MMC_RINT                (SUNIV_MMC0_BASE + 0x38UL)
#define MMC_STATUS              (SUNIV_MMC0_BASE + 0x3CUL)
#define MMC_FTRGL               (SUNIV_MMC0_BASE + 0x40UL)
#define MMC_FIFO                (SUNIV_MMC0_BASE + 0x200UL)

#define MMC_GCTRL_SOFT_RST      BIT(0)
#define MMC_GCTRL_FIFO_RST      BIT(1)
#define MMC_GCTRL_DMA_RST       BIT(2)
#define MMC_GCTRL_RESET         (MMC_GCTRL_SOFT_RST | MMC_GCTRL_FIFO_RST | MMC_GCTRL_DMA_RST)
#define MMC_GCTRL_AHB_ACCESS    BIT(31)

#define MMC_CLK_ENABLE          BIT(16)
#define MMC_CLK_DIV_MASK        0xFFUL

#define MMC_CMD_RESP_EXPIRE     BIT(6)
#define MMC_CMD_CHK_CRC         BIT(8)
#define MMC_CMD_DATA_EXPIRE     BIT(9)
#define MMC_CMD_WRITE           BIT(10)
#define MMC_CMD_WAIT_PRE_OVER   BIT(13)
#define MMC_CMD_SEND_INIT_SEQ   BIT(15)
#define MMC_CMD_UPCLK_ONLY      BIT(21)
#define MMC_CMD_START           BIT(31)

#define MMC_RINT_RESP_ERR       BIT(1)
#define MMC_RINT_CMD_DONE       BIT(2)
#define MMC_RINT_DATA_OVER      BIT(3)
#define MMC_RINT_RCRC_ERR       BIT(6)
#define MMC_RINT_DCRC_ERR       BIT(7)
#define MMC_RINT_RTO            BIT(8)
#define MMC_RINT_DTO            BIT(9)
#define MMC_RINT_FIFO_ERR       BIT(11)
#define MMC_RINT_HLOCK          BIT(12)
#define MMC_RINT_SBIT_ERR       BIT(13)
#define MMC_RINT_EBIT_ERR       BIT(15)
#define MMC_RINT_ERR_BITS       (MMC_RINT_RESP_ERR | MMC_RINT_RCRC_ERR | MMC_RINT_DCRC_ERR | \
                                 MMC_RINT_RTO | MMC_RINT_DTO | MMC_RINT_FIFO_ERR | \
                                 MMC_RINT_HLOCK | MMC_RINT_SBIT_ERR | MMC_RINT_EBIT_ERR)

#define MMC_STATUS_FIFO_EMPTY   BIT(2)
#define MMC_STATUS_FIFO_FULL    BIT(3)
#define MMC_STATUS_CARD_BUSY    BIT(9)

/* SDIO CCCR / FBR registers */
#define SDIO_CCCR_CCCR          0x00U
#define SDIO_CCCR_IOEx          0x02U
#define SDIO_CCCR_IORx          0x03U
#define SDIO_CCCR_IENx          0x04U
#define SDIO_CCCR_ABORT         0x06U
#define SDIO_CCCR_IF            0x07U
#define SDIO_CCCR_CAPS          0x08U
#define SDIO_CCCR_CIS           0x09U
#define SDIO_CCCR_SPEED         0x13U

#define SDIO_BUS_WIDTH_4BIT     0x02U
#define SDIO_BUS_CD_DISABLE     0x80U
#define SDIO_CCCR_CAP_LSC       0x40U
#define SDIO_CCCR_CAP_4BLS      0x80U

#define SDIO_FBR_BLKSIZE_LO(f)  ((uint32_t)(f) * 0x100U + 0x10U)
#define SDIO_FBR_BLKSIZE_HI(f)  ((uint32_t)(f) * 0x100U + 0x11U)

#define SDIO_R5_ERR_MASK        0xCF00UL

static bsp_sdio_info_t   s_sdio;
static SemaphoreHandle_t s_bus_mtx = NULL;
static bsp_sdio_irq_cb_t s_wirq_cb = NULL;
static void             *s_wirq_arg = NULL;

static void sdio_delay_ms(uint32_t ms)
{
    if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
        vTaskDelay(pdMS_TO_TICKS(ms));
    } else {
        bsp_mdelay(ms);
    }
}

void bsp_sdio_lock(void)
{
    if (s_bus_mtx && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
        (void)xSemaphoreTake(s_bus_mtx, portMAX_DELAY);
    }
}

void bsp_sdio_unlock(void)
{
    if (s_bus_mtx && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
        (void)xSemaphoreGive(s_bus_mtx);
    }
}

static int sdio_set_mod_clk(uint32_t hz)
{
    uint32_t pll_sel;
    uint32_t pll_hz;
    uint32_t div;
    uint32_t n = 0;
    uint32_t oclk_dly = 0;
    uint32_t sclk_dly = 0;

    if (hz <= 24000000UL) {
        pll_sel = 0U; /* OSC24M */
        pll_hz = SUNIV_OSC24M_HZ;
    } else {
        pll_sel = 1U; /* PLL_PERIPH */
        pll_hz = bsp_ccu_get_periph_hz();
    }

    div = (pll_hz + hz - 1U) / hz;
    if (div == 0U) {
        div = 1U;
    }
    while (div > 16U) {
        n++;
        div = (div + 1U) / 2U;
    }
    if (n > 3U) {
        return -1;
    }

    if (hz <= 400000UL || (n == 0U && div <= 1U)) {
        oclk_dly = 0U;
        sclk_dly = 0U;
    } else if (hz <= 25000000UL) {
        oclk_dly = 0U;
        sclk_dly = (div > 5U) ? 5U : (div - 1U);
    } else {
        oclk_dly = (div > 3U) ? 3U : (div - 1U);
        sclk_dly = (div > 4U) ? 4U : (div - 1U);
    }

    REG32(CCU_MMC0_CLK_REG) = BIT(31) | (pll_sel << 24) | (sclk_dly << 20) |
                              (n << 16) | (oclk_dly << 8) | ((div - 1U) & 0x0FU);
    s_sdio.clock_hz = pll_hz / ((1UL << n) * div);
    return 0;
}

static int sdio_update_clk(void)
{
    uint64_t deadline = bsp_timer_get_us64() + 500000ULL;

    REG32(MMC_CMD) = MMC_CMD_START | MMC_CMD_UPCLK_ONLY | MMC_CMD_WAIT_PRE_OVER;
    while (REG32(MMC_CMD) & MMC_CMD_START) {
        if (bsp_timer_get_us64() > deadline) {
            return -1;
        }
    }
    REG32(MMC_RINT) = REG32(MMC_RINT);
    return 0;
}

int bsp_sdio_set_clock(uint32_t hz)
{
    uint32_t rval = REG32(MMC_CLKCR);

    rval &= ~MMC_CLK_ENABLE;
    REG32(MMC_CLKCR) = rval;
    if (sdio_update_clk() != 0) {
        return -1;
    }

    if (sdio_set_mod_clk(hz) != 0) {
        return -1;
    }

    /* Keep SDIO clock running (no BIT(17) low-power idle gate) */
    rval &= ~(MMC_CLK_DIV_MASK | BIT(17));
    rval |= MMC_CLK_ENABLE;
    REG32(MMC_CLKCR) = rval;
    return sdio_update_clk();
}

static int sdio_wait_rint(uint32_t done_bit, uint32_t timeout_ms)
{
    uint64_t deadline = bsp_timer_get_us64() + (uint64_t)timeout_ms * 1000ULL;
    for (;;) {
        uint32_t st = REG32(MMC_RINT);
        if (st & MMC_RINT_ERR_BITS) {
            return -2;
        }
        if (st & done_bit) {
            return 0;
        }
        if (bsp_timer_get_us64() > deadline) {
            return -3;
        }
    }
}

static int sdio_xfer_cpu(void *buf, size_t byte_len, bool reading)
{
    uint32_t status_bit = reading ? MMC_STATUS_FIFO_EMPTY : MMC_STATUS_FIFO_FULL;
    uint64_t deadline = bsp_timer_get_us64() + 2000000ULL;
    uint8_t *p = (uint8_t *)buf;
    size_t rem = byte_len;

    REG32(MMC_GCTRL) |= MMC_GCTRL_AHB_ACCESS;

    if ((((uintptr_t)p) & 3U) == 0U) {
        uint32_t *wp = (uint32_t *)p;
        while (rem >= 4U) {
            while (REG32(MMC_STATUS) & status_bit) {
                if (REG32(MMC_RINT) & MMC_RINT_ERR_BITS) return -2;
                if (bsp_timer_get_us64() > deadline) return -3;
            }
            if (reading) {
                *wp++ = REG32(MMC_FIFO);
            } else {
                REG32(MMC_FIFO) = *wp++;
            }
            rem -= 4U;
        }
        p = (uint8_t *)wp;
    } else {
        while (rem >= 4U) {
            while (REG32(MMC_STATUS) & status_bit) {
                if (REG32(MMC_RINT) & MMC_RINT_ERR_BITS) return -2;
                if (bsp_timer_get_us64() > deadline) return -3;
            }
            if (reading) {
                uint32_t w = REG32(MMC_FIFO);
                memcpy(p, &w, 4U);
            } else {
                uint32_t w = 0U;
                memcpy(&w, p, 4U);
                REG32(MMC_FIFO) = w;
            }
            p += 4U;
            rem -= 4U;
        }
    }

    if (rem > 0U) {
        while (REG32(MMC_STATUS) & status_bit) {
            if (REG32(MMC_RINT) & MMC_RINT_ERR_BITS) return -2;
            if (bsp_timer_get_us64() > deadline) return -3;
        }
        if (reading) {
            uint32_t w = REG32(MMC_FIFO);
            memcpy(p, &w, rem);
        } else {
            uint32_t w = 0U;
            memcpy(&w, p, rem);
            REG32(MMC_FIFO) = w;
        }
    }
    return 0;
}

static int sdio_send_raw_cmd(uint32_t cmdidx, uint32_t arg, bool has_resp,
                             bool check_crc, bool wait_busy, uint32_t *resp,
                             void *data_buf, uint32_t blksz, uint32_t total_bytes,
                             bool is_write)
{
    uint32_t cmdval = MMC_CMD_START | (cmdidx & 0x3FU);
    int err = 0;

    if (cmdidx == 0U) {
        cmdval |= MMC_CMD_SEND_INIT_SEQ;
    }
    if (has_resp) {
        cmdval |= MMC_CMD_RESP_EXPIRE;
    }
    if (check_crc) {
        cmdval |= MMC_CMD_CHK_CRC;
    }

    REG32(MMC_RINT) = 0xFFFFFFFFUL;
    REG32(MMC_ARG) = arg;

    if (total_bytes > 0U && data_buf != NULL) {
        cmdval |= MMC_CMD_DATA_EXPIRE | MMC_CMD_WAIT_PRE_OVER;
        if (is_write) {
            cmdval |= MMC_CMD_WRITE;
        }
        REG32(MMC_BLKSZ) = blksz;
        REG32(MMC_BYTECNT) = total_bytes;
        REG32(MMC_CMD) = cmdval;

        err = sdio_xfer_cpu(data_buf, total_bytes, !is_write);
        if (err != 0) {
            goto out;
        }
    } else {
        REG32(MMC_CMD) = cmdval;
    }

    err = sdio_wait_rint(MMC_RINT_CMD_DONE, 500U);
    if (err != 0) {
        goto out;
    }

    if (total_bytes > 0U && data_buf != NULL) {
        err = sdio_wait_rint(MMC_RINT_DATA_OVER, 2000U);
        if (err != 0) {
            goto out;
        }
    }

    if (wait_busy) {
        uint64_t deadline = bsp_timer_get_us64() + 1000000ULL;
        while (REG32(MMC_STATUS) & MMC_STATUS_CARD_BUSY) {
            if (bsp_timer_get_us64() > deadline) {
                err = -3;
                goto out;
            }
        }
    }

    if (resp && has_resp) {
        *resp = REG32(MMC_RESP0);
    }

out:
    {
        uint32_t rint = REG32(MMC_RINT);
        uint32_t st = REG32(MMC_STATUS);
        uint32_t r0 = REG32(MMC_RESP0);
        s_sdio.last_cmd    = (uint8_t)cmdidx;
        s_sdio.last_err    = (int8_t)err;
        s_sdio.last_rint   = rint;
        s_sdio.last_status = st;
        s_sdio.last_resp0  = r0;

        if (err != 0) {
            uint64_t rst_dl;
            printf("[sdio] cmd=%lu len=%lu err=%d rint=0x%08lx st=0x%08lx\n",
                   (unsigned long)cmdidx, (unsigned long)total_bytes, err,
                   (unsigned long)rint, (unsigned long)st);
            REG32(MMC_GCTRL) = MMC_GCTRL_RESET;
            rst_dl = bsp_timer_get_us64() + 10000ULL;
            while (REG32(MMC_GCTRL) & MMC_GCTRL_RESET) {
                if (bsp_timer_get_us64() > rst_dl) {
                    break;
                }
            }
            (void)sdio_update_clk();
        }
    }
    REG32(MMC_RINT) = 0xFFFFFFFFUL;
    REG32(MMC_GCTRL) |= MMC_GCTRL_FIFO_RST;
    return err;
}

int bsp_sdio_cmd52_read(uint8_t func, uint32_t addr, uint8_t *val)
{
    uint32_t resp = 0U;
    uint32_t arg = ((uint32_t)(func & 7U) << 28) | ((addr & 0x1FFFFUL) << 9);
    int rc = sdio_send_raw_cmd(52U, arg, true, true, false, &resp, NULL, 0U, 0U, false);
    if (rc != 0) {
        return rc;
    }
    if (resp & SDIO_R5_ERR_MASK) {
        return -5;
    }
    if (val) {
        *val = (uint8_t)(resp & 0xFFU);
    }
    return 0;
}

int bsp_sdio_cmd52_write(uint8_t func, uint32_t addr, uint8_t val)
{
    uint32_t resp = 0U;
    uint32_t arg = BIT(31) | ((uint32_t)(func & 7U) << 28) |
                   ((addr & 0x1FFFFUL) << 9) | (uint32_t)val;
    int rc = sdio_send_raw_cmd(52U, arg, true, true, false, &resp, NULL, 0U, 0U, false);
    if (rc != 0) {
        return rc;
    }
    if (resp & SDIO_R5_ERR_MASK) {
        return -5;
    }
    return 0;
}

static int sdio_cmd53_chunk(uint8_t func, uint32_t addr, bool incr_addr,
                            bool is_write, bool block_mode, uint32_t count,
                            void *buf, uint32_t blksz, uint32_t total_bytes)
{
    uint32_t resp = 0U;
    uint32_t cnt_field = (count == 512U) ? 0U : (count & 0x1FFU);
    uint32_t arg = (is_write ? BIT(31) : 0U) |
                   ((uint32_t)(func & 7U) << 28) |
                   (block_mode ? BIT(27) : 0U) |
                   (incr_addr ? BIT(26) : 0U) |
                   ((addr & 0x1FFFFUL) << 9) |
                   cnt_field;
    int rc = sdio_send_raw_cmd(53U, arg, true, true, false, &resp,
                               buf, blksz, total_bytes, is_write);
    if (rc != 0) {
        return rc;
    }
    if (resp & SDIO_R5_ERR_MASK) {
        return -5;
    }
    return 0;
}

static int sdio_cmd53_rw(uint8_t func, uint32_t addr, bool incr_addr,
                         bool is_write, void *buf, size_t len)
{
    if (!buf || len == 0U) {
        return -1;
    }
    uint32_t blksz = s_sdio.block_size ? s_sdio.block_size : 64U;
    uint8_t *p = (uint8_t *)buf;
    size_t rem = len;
    uint32_t cur_addr = addr;

    /* Respect XR819 MMC_QUIRK_BROKEN_BYTE_MODE_512:
     * any transfer >= blksz uses Block Mode; remainder (< blksz) uses Byte Mode. */
    while (rem >= blksz) {
        uint32_t blocks = (uint32_t)(rem / blksz);
        if (blocks > 511U) {
            blocks = 511U;
        }
        uint32_t bytes = blocks * blksz;
        int rc = sdio_cmd53_chunk(func, cur_addr, incr_addr, is_write,
                                  true, blocks, p, blksz, bytes);
        if (rc != 0) {
            return rc;
        }
        p += bytes;
        rem -= bytes;
        if (incr_addr) {
            cur_addr += bytes;
        }
    }

    if (rem > 0U) {
        int rc = sdio_cmd53_chunk(func, cur_addr, incr_addr, is_write,
                                  false, (uint32_t)rem, p, (uint32_t)rem, (uint32_t)rem);
        if (rc != 0) {
            return rc;
        }
    }
    return 0;
}

int bsp_sdio_cmd53_read(uint8_t func, uint32_t addr, bool incr_addr, void *buf, size_t len)
{
    return sdio_cmd53_rw(func, addr, incr_addr, false, buf, len);
}

int bsp_sdio_cmd53_write(uint8_t func, uint32_t addr, bool incr_addr, const void *buf, size_t len)
{
    return sdio_cmd53_rw(func, addr, incr_addr, true, (void *)buf, len);
}

size_t bsp_sdio_align_len(size_t len)
{
    size_t blksz = s_sdio.block_size ? (size_t)s_sdio.block_size : 64U;
    if (len == 0U) {
        return 4U;
    }
    if (len < blksz) {
        size_t aligned = (len + 3U) & ~3U;
        /* Avoid byte-mode 512 quirk: if rounding hits blksz, it will run in block mode */
        return aligned;
    }
    return ((len + blksz - 1U) / blksz) * blksz;
}

int bsp_sdio_set_block_size(uint8_t func, uint16_t blksz)
{
    if (func == 0U || func > 7U || blksz == 0U || blksz > 2048U) {
        return -1;
    }
    int rc = bsp_sdio_cmd52_write(0U, SDIO_FBR_BLKSIZE_LO(func), (uint8_t)(blksz & 0xFFU));
    if (rc != 0) {
        return rc;
    }
    rc = bsp_sdio_cmd52_write(0U, SDIO_FBR_BLKSIZE_HI(func), (uint8_t)((blksz >> 8) & 0xFFU));
    if (rc != 0) {
        return rc;
    }
    if (func == 1U) {
        s_sdio.block_size = blksz;
    }
    return 0;
}

static void sdio_parse_cis_manfid(void)
{
    uint8_t c0 = 0, c1 = 0, c2 = 0;
    if (bsp_sdio_cmd52_read(0U, SDIO_CCCR_CIS + 0U, &c0) != 0 ||
        bsp_sdio_cmd52_read(0U, SDIO_CCCR_CIS + 1U, &c1) != 0 ||
        bsp_sdio_cmd52_read(0U, SDIO_CCCR_CIS + 2U, &c2) != 0) {
        return;
    }
    uint32_t ptr = (uint32_t)c0 | ((uint32_t)c1 << 8) | ((uint32_t)c2 << 16);
    if (ptr < 0x1000U || ptr > 0x17000U) {
        return;
    }

    for (int iter = 0; iter < 32; iter++) {
        uint8_t code = 0U, link = 0U;
        if (bsp_sdio_cmd52_read(0U, ptr, &code) != 0) {
            break;
        }
        if (code == 0xFFU) {
            break;
        }
        if (code == 0x00U) {
            ptr++;
            continue;
        }
        if (bsp_sdio_cmd52_read(0U, ptr + 1U, &link) != 0) {
            break;
        }
        if (code == 0x20U && link >= 4U) {
            uint8_t v[4] = {0};
            for (int i = 0; i < 4; i++) {
                (void)bsp_sdio_cmd52_read(0U, ptr + 2U + (uint32_t)i, &v[i]);
            }
            s_sdio.vendor_id = (uint16_t)v[0] | ((uint16_t)v[1] << 8);
            s_sdio.device_id = (uint16_t)v[2] | ((uint16_t)v[3] << 8);
            return;
        }
        ptr += 2U + (uint32_t)link;
    }
}

void bsp_sdio_hw_reset(void)
{
    /* Enable PIO clock */
    REG32(CCU_BUS_CLK_GATING2) |= BIT(19);

    /* B0.1 DTS: PE2 = XR819 RSTN (GPIO_ACTIVE_LOW), post-power-on-delay-ms = 50 */
    uint32_t cfg = REG32(PIO_PE_CFG0);
    cfg &= ~(0x7UL << 8);
    cfg |= (0x1UL << 8); /* PE2 = Output */
    REG32(PIO_PE_CFG0) = cfg;

    REG32(PIO_PE_DAT) &= ~BIT(2); /* Assert reset (LOW) */
    sdio_delay_ms(20);
    REG32(PIO_PE_DAT) |= BIT(2);  /* Release reset (HIGH) */
    sdio_delay_ms(60);            /* >= 50ms post-power-on-delay-ms */
}

static void sdio_pe3_isr(uint32_t irq, void *arg)
{
    (void)irq;
    (void)arg;
    uint32_t sta = REG32(PIO_PE_INT_STA);
    if (sta & BIT(3)) {
        REG32(PIO_PE_INT_STA) = BIT(3);
        s_sdio.irq_count++;
        if (s_wirq_cb) {
            s_wirq_cb(s_wirq_arg);
        }
    }
}

int bsp_sdio_enable_wirq(bsp_sdio_irq_cb_t cb, void *arg)
{
    s_wirq_cb = cb;
    s_wirq_arg = arg;

    REG32(CCU_BUS_CLK_GATING2) |= BIT(19);

    /* Configure PE3 as EINT (func 6) with pull-down */
    uint32_t cfg = REG32(PIO_PE_CFG0);
    cfg &= ~(0x7UL << 12);
    cfg |= (0x6UL << 12);
    REG32(PIO_PE_CFG0) = cfg;

    uint32_t pul = REG32(PIO_PE_PUL0);
    pul &= ~(0x3UL << 6);
    pul |= (0x2UL << 6); /* Pull-down */
    REG32(PIO_PE_PUL0) = pul;

    /* Rising edge trigger on PE_EINT3 (4 bits per pin, 0x0 = positive edge) */
    uint32_t icfg = REG32(PIO_PE_INT_CFG0);
    icfg &= ~(0xFUL << 12);
    REG32(PIO_PE_INT_CFG0) = icfg;

    /* Debounce clock = 24MHz HOSC, prescaler = 1 */
    REG32(PIO_PE_INT_DEB) = BIT(0);
    REG32(PIO_PE_INT_STA) = BIT(3);

    bsp_intc_register(SUNIV_IRQ_PIOE, sdio_pe3_isr, NULL);
    bsp_intc_enable(SUNIV_IRQ_PIOE);

    REG32(PIO_PE_INT_CTL) |= BIT(3);
    return 0;
}

void bsp_sdio_disable_wirq(void)
{
    REG32(PIO_PE_INT_CTL) &= ~BIT(3);
    REG32(PIO_PE_INT_STA) = BIT(3);
    bsp_intc_disable(SUNIV_IRQ_PIOE);
    s_wirq_cb = NULL;
    s_wirq_arg = NULL;
}

int bsp_sdio_init(void)
{
    uint32_t val;
    uint32_t resp = 0U;
    uint64_t deadline;
    int rc;

    if (!s_bus_mtx) {
        s_bus_mtx = xSemaphoreCreateMutex();
    }

    bsp_sdio_disable_wirq();
    bsp_sdio_lock();
    memset(&s_sdio, 0, sizeof(s_sdio));

    /* Enable PIO clock and capture pre-reset PE_DAT snapshot */
    REG32(CCU_BUS_CLK_GATING2) |= BIT(19);
    s_sdio.pe_dat_pre = REG32(PIO_PE_DAT);

    /*
     * Clean power-on / warm-reboot reset sequence for XR819:
     * 1. Gate off MMC0 clock and put PF0..PF5 into Hi-Z input (no pull-up) so
     *    SDIO lines cannot back-power XR819 while PE2 is asserted LOW.
     * 2. Assert PE2 LOW (active-low reset) for 80ms, then release HIGH and
     *    wait 80ms for internal LDO/oscillator POR to settle.
     * 3. Only afterwards enable MMC0 clock and PF0..PF5 SDIO pins.
     */
    REG32(CCU_MMC0_CLK_REG) = 0U;
    REG32(PIO_PF_CFG0) &= ~0x00FFFFFFUL;
    REG32(PIO_PF_PUL0) &= ~0x00000FFFUL;

    REG32(PIO_PE_DAT) &= ~BIT(2); /* Clear output latch before enabling output */
    val = REG32(PIO_PE_CFG0);
    val &= ~(0x7UL << 8);
    val |= (0x1UL << 8); /* PE2 = Output */
    REG32(PIO_PE_CFG0) = val;
    REG32(PIO_PE_DAT) &= ~BIT(2); /* Assert reset (LOW) */

    sdio_delay_ms(80);
    REG32(PIO_PE_DAT) |= BIT(2);  /* Release reset (HIGH) */
    sdio_delay_ms(80);

    /* Now enable and reset MMC0 bus clock & controller */
    REG32(CCU_BUS_CLK_GATING0) |= BIT(8);
    REG32(CCU_BUS_SOFT_RST0) &= ~BIT(8);
    bsp_udelay(10);
    REG32(CCU_BUS_SOFT_RST0) |= BIT(8);
    bsp_udelay(10);

    if (sdio_set_mod_clk(24000000UL) != 0) {
        bsp_sdio_unlock();
        return -1;
    }
    bsp_udelay(10);

    /* Configure PF0..PF5 to Function 2 (MMC0) with pull-up & drive level 2 */
    val = REG32(PIO_PF_CFG0);
    val &= ~0x00FFFFFFUL;
    val |= 0x00222222UL;
    REG32(PIO_PF_CFG0) = val;

    val = REG32(PIO_PF_DRV0);
    val &= ~0x00000FFFUL;
    val |= 0x00000AAAUL;
    REG32(PIO_PF_DRV0) = val;

    val = REG32(PIO_PF_PUL0);
    val &= ~0x00000FFFUL;
    val |= 0x00000555UL;
    REG32(PIO_PF_PUL0) = val;

    /* Reset MMC0 controller */
    REG32(MMC_GCTRL) = MMC_GCTRL_RESET;
    deadline = bsp_timer_get_us64() + 10000ULL;
    while (REG32(MMC_GCTRL) & MMC_GCTRL_RESET) {
        if (bsp_timer_get_us64() > deadline) {
            break;
        }
    }
    REG32(MMC_TIMEOUT) = 0xFFFFFFFFUL;
    REG32(MMC_IMASK) = 0U;
    REG32(MMC_RINT) = 0xFFFFFFFFUL;
    REG32(MMC_FTRGL) = 0x20070008UL;
    REG32(MMC_WIDTH) = 0U; /* 1-bit initially */

    if (bsp_sdio_set_clock(400000UL) != 0) {
        bsp_sdio_unlock();
        return -2;
    }
    sdio_delay_ms(2);

    s_sdio.pe_cfg0 = REG32(PIO_PE_CFG0);
    s_sdio.pe_dat  = REG32(PIO_PE_DAT);
    s_sdio.pf_cfg0 = REG32(PIO_PF_CFG0);
    s_sdio.ccu_clk = REG32(CCU_MMC0_CLK_REG);

    /* CMD0 with MMC_CMD_SEND_INIT_SEQ (80 init clocks) */
    (void)sdio_send_raw_cmd(0U, 0U, false, false, false, NULL, NULL, 0U, 0U, false);
    sdio_delay_ms(5);

    /* SDIO I/O Reset via CMD52 CCCR_ABORT (0x06) = 0x08 (matches mmc_sdio_reset) */
    (void)bsp_sdio_cmd52_write(0U, SDIO_CCCR_ABORT, 0x08U);
    sdio_delay_ms(5);

    /* CMD5: IO_SEND_OP_COND (probe OCR, R4 has no CRC) with retries */
    rc = -1;
    for (int retry = 0; retry < 4; retry++) {
        rc = sdio_send_raw_cmd(5U, 0U, true, false, false, &resp, NULL, 0U, 0U, false);
        if (rc == 0) {
            break;
        }
        sdio_delay_ms(15);
    }
    if (rc != 0) {
        printf("[sdio] CMD5 probe failed (rc=%d rint=0x%08lx st=0x%08lx pe=0x%08lx)\n",
               rc, (unsigned long)s_sdio.last_rint, (unsigned long)s_sdio.last_status,
               (unsigned long)s_sdio.pe_dat);
        bsp_sdio_unlock();
        return -3;
    }

    s_sdio.num_funcs = (uint8_t)((resp >> 28) & 0x07U);
    uint32_t card_ocr = resp & 0x00FFFFFFUL;
    uint32_t req_ocr = card_ocr & 0x00FF8000UL;
    if (req_ocr == 0U) {
        req_ocr = 0x00300000UL; /* 3.2-3.4V fallback */
    }
    if (s_sdio.num_funcs == 0U) {
        printf("[sdio] CMD5 reports 0 I/O functions (resp=0x%08lx)\n", (unsigned long)resp);
        bsp_sdio_unlock();
        return -4;
    }

    /* Poll CMD5 until I/O ready (bit 31) */
    deadline = bsp_timer_get_us64() + 1000000ULL;
    for (;;) {
        rc = sdio_send_raw_cmd(5U, req_ocr, true, false, false, &resp, NULL, 0U, 0U, false);
        if (rc != 0) {
            bsp_sdio_unlock();
            return -5;
        }
        if (resp & BIT(31)) {
            s_sdio.ocr = resp & 0x00FFFFFFUL;
            break;
        }
        if (bsp_timer_get_us64() > deadline) {
            printf("[sdio] CMD5 ready timeout (resp=0x%08lx)\n", (unsigned long)resp);
            bsp_sdio_unlock();
            return -6;
        }
        sdio_delay_ms(5);
    }

    /* CMD3: SEND_RELATIVE_ADDR (R6) */
    rc = sdio_send_raw_cmd(3U, 0U, true, true, false, &resp, NULL, 0U, 0U, false);
    if (rc != 0) {
        bsp_sdio_unlock();
        return -7;
    }
    s_sdio.rca = (uint16_t)(resp >> 16);

    /* CMD7: SELECT_CARD */
    rc = sdio_send_raw_cmd(7U, ((uint32_t)s_sdio.rca) << 16, true, true, true,
                           &resp, NULL, 0U, 0U, false);
    if (rc != 0) {
        bsp_sdio_unlock();
        return -8;
    }

    /* Read CIS Manufacturer/Device ID */
    sdio_parse_cis_manfid();

    /* Switch to 4-bit bus width if card supports it */
    uint8_t caps = 0U, bus_if = 0U;
    s_sdio.bus_width = 1U;
    if (bsp_sdio_cmd52_read(0U, SDIO_CCCR_CAPS, &caps) == 0 &&
        (!(caps & SDIO_CCCR_CAP_LSC) || (caps & SDIO_CCCR_CAP_4BLS))) {
        if (bsp_sdio_cmd52_read(0U, SDIO_CCCR_IF, &bus_if) == 0) {
            bus_if = (uint8_t)((bus_if & ~0x03U) | SDIO_BUS_WIDTH_4BIT | SDIO_BUS_CD_DISABLE);
            if (bsp_sdio_cmd52_write(0U, SDIO_CCCR_IF, bus_if) == 0) {
                REG32(MMC_WIDTH) = 1U; /* 4-bit */
                s_sdio.bus_width = 4U;
            }
        }
    }

    /* Switch to rock-solid 24 MHz (OSC24M/1, 0 phase delay) */
    if (bsp_sdio_set_clock(24000000UL) != 0) {
        bsp_sdio_unlock();
        return -9;
    }

    /* Enable Function 1 and wait for IORx bit 1 */
    uint8_t ioex = 0U, iorx = 0U;
    rc = bsp_sdio_cmd52_read(0U, SDIO_CCCR_IOEx, &ioex);
    if (rc != 0 || bsp_sdio_cmd52_write(0U, SDIO_CCCR_IOEx, (uint8_t)(ioex | BIT(1))) != 0) {
        bsp_sdio_unlock();
        return -10;
    }
    deadline = bsp_timer_get_us64() + 500000ULL;
    for (;;) {
        rc = bsp_sdio_cmd52_read(0U, SDIO_CCCR_IORx, &iorx);
        if (rc == 0 && (iorx & BIT(1))) {
            break;
        }
        if (bsp_timer_get_us64() > deadline) {
            bsp_sdio_unlock();
            return -11;
        }
        sdio_delay_ms(2);
    }

    /* Enable SDIO master + Function 1 interrupts (matches xradio sdio_enableint) */
    uint8_t ienx = 0U;
    if (bsp_sdio_cmd52_read(0U, SDIO_CCCR_IENx, &ienx) == 0) {
        (void)bsp_sdio_cmd52_write(0U, SDIO_CCCR_IENx, (uint8_t)(ienx | BIT(0) | BIT(1)));
    }

    /* Default block size 64 bytes for Function 1 (keeps 1568B full-MTU WSM TX frames
     * aligned to 1600B <= XR819 1632B HIF input buffer without 512B block overshooting) */
    rc = bsp_sdio_set_block_size(1U, 64U);
    if (rc != 0) {
        bsp_sdio_unlock();
        return -12;
    }

    s_sdio.initialized = true;
    printf("[sdio] enumerated RCA=0x%04x VID=0x%04x PID=0x%04x funcs=%u width=%u-bit clk=%lu Hz blksz=%u\n",
           (unsigned)s_sdio.rca, (unsigned)s_sdio.vendor_id, (unsigned)s_sdio.device_id,
           (unsigned)s_sdio.num_funcs, (unsigned)s_sdio.bus_width,
           (unsigned long)s_sdio.clock_hz, (unsigned)s_sdio.block_size);

    bsp_sdio_unlock();
    return 0;
}

void bsp_sdio_deinit(void)
{
    bsp_sdio_disable_wirq();
    bsp_sdio_lock();
    if (s_sdio.initialized) {
        (void)bsp_sdio_cmd52_write(0U, SDIO_CCCR_IOEx, 0U);
        s_sdio.initialized = false;
    }
    /* Hold XR819 in reset */
    REG32(PIO_PE_DAT) &= ~BIT(2);
    bsp_sdio_unlock();
}

void bsp_sdio_get_info(bsp_sdio_info_t *out)
{
    if (out) {
        *out = s_sdio;
    }
}
