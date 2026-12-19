#include "bsp_spi.h"
#include "bsp_ccu.h"
#include "bsp_timer.h"
#include "suniv_regs.h"

#define CCU_BUS_CLK_GATING0     (SUNIV_CCU_BASE + 0x060)
#define CCU_BUS_SOFT_RST0       (SUNIV_CCU_BASE + 0x2C0)

/* Port C (index 2): base = PIO + 2 * 0x24 = PIO + 0x48 */
#define PIO_PC_CFG0             (SUNIV_PIO_BASE + 0x48 + 0x00)
#define PIO_PC_PUL0             (SUNIV_PIO_BASE + 0x48 + 0x1C)

#define SPI0_FIFO_DEPTH         64U

#define SPI_GBL_CTL_REG         (SUNIV_SPI0_BASE + 0x04)
#define SPI_TFR_CTL_REG         (SUNIV_SPI0_BASE + 0x08)
#define SPI_INT_CTL_REG         (SUNIV_SPI0_BASE + 0x10)
#define SPI_INT_STA_REG         (SUNIV_SPI0_BASE + 0x14)
#define SPI_FIFO_CTL_REG        (SUNIV_SPI0_BASE + 0x18)
#define SPI_FIFO_STA_REG        (SUNIV_SPI0_BASE + 0x1C)
#define SPI_CLK_CTL_REG         (SUNIV_SPI0_BASE + 0x24)
#define SPI_BURST_CNT_REG       (SUNIV_SPI0_BASE + 0x30)
#define SPI_XMIT_CNT_REG        (SUNIV_SPI0_BASE + 0x34)
#define SPI_BURST_CTL_CNT_REG   (SUNIV_SPI0_BASE + 0x38)
#define SPI_TXDATA_REG          (SUNIV_SPI0_BASE + 0x200)
#define SPI_RXDATA_REG          (SUNIV_SPI0_BASE + 0x300)

#define REG8(addr)              (*(volatile uint8_t *)(uintptr_t)(addr))

#define SPI_GBL_BUS_ENABLE      BIT(0)
#define SPI_GBL_MASTER          BIT(1)
#define SPI_GBL_TP              BIT(7)
#define SPI_GBL_RST             BIT(31)

#define SPI_TFR_CS_MANUAL       BIT(6)
#define SPI_TFR_CS_LEVEL        BIT(7)
#define SPI_TFR_DHB             BIT(8)
#define SPI_TFR_SDC             BIT(11)
#define SPI_TFR_SDM             BIT(13)
#define SPI_TFR_XCH             BIT(31)

#define SPI_BCC_DRM             BIT(28) /* Master Dual Mode RX Enable (F1C200s 7.3.7.11) */

#define SPI_INT_TC              BIT(12)

#define SPI_FIFO_RF_RST         BIT(15)
#define SPI_FIFO_TF_RST         BIT(31)

void bsp_spi0_set_speed(uint32_t speed_hz)
{
    uint32_t ahb_hz = bsp_ccu_get_ahb_hz();
    uint32_t div_cdr1;
    uint32_t div_cdr2;
    uint32_t clk_reg;
    uint32_t tfr;
    uint32_t eff_hz;

    if (speed_hz == 0U) {
        speed_hz = 20000000UL;
    }
    div_cdr1 = (ahb_hz + speed_hz - 1U) / speed_hz;
    if (div_cdr1 == 0U) {
        div_cdr1 = 1U;
    }
    div_cdr2 = (div_cdr1 + 1U) / 2U;
    if (div_cdr2 == 0U) {
        div_cdr2 = 1U;
    }

    if (div_cdr2 <= 256U) {
        clk_reg = ((div_cdr2 - 1U) & 0xFFU) | BIT(12); /* DRS=1: AHB / (2 * div_cdr2) */
        eff_hz = ahb_hz / (2U * div_cdr2);
    } else {
        uint32_t p = 0U;
        while ((1UL << p) < div_cdr1 && p < 15U) {
            p++;
        }
        clk_reg = (p & 0x0FU) << 8;
        eff_hz = ahb_hz / (1UL << p);
    }

    REG32(SPI_CLK_CTL_REG) = clk_reg;

    tfr = REG32(SPI_TFR_CTL_REG);
    tfr &= ~(SPI_TFR_SDM | SPI_TFR_SDC);
    if (eff_hz <= 24000000UL) {
        tfr |= SPI_TFR_SDM;
    } else if (eff_hz >= 60000000UL) {
        tfr |= SPI_TFR_SDC;
    }
    REG32(SPI_TFR_CTL_REG) = tfr;
}

void bsp_spi0_init(uint32_t speed_hz)
{
    uint32_t val;

    /* Enable PIO and SPI0 bus clock, reset SPI0 */
    REG32(SUNIV_CCU_BASE + 0x068) |= BIT(19);
    REG32(CCU_BUS_CLK_GATING0) |= BIT(20);
    REG32(CCU_BUS_SOFT_RST0) &= ~BIT(20);
    bsp_udelay(10);
    REG32(CCU_BUS_SOFT_RST0) |= BIT(20);
    bsp_udelay(10);

    /* Configure PC0(CLK), PC1(CS), PC2(MISO), PC3(MOSI) to function 2 (SPI0) */
    val = REG32(PIO_PC_CFG0);
    val &= ~0x0000FFFFUL;
    val |= (0x2UL << 0) | (0x2UL << 4) | (0x2UL << 8) | (0x2UL << 12);
    REG32(PIO_PC_CFG0) = val;

    /* Pull-up on PC0..PC3 */
    val = REG32(PIO_PC_PUL0);
    val &= ~0x000000FFUL;
    val |= (0x1UL << 0) | (0x1UL << 2) | (0x1UL << 4) | (0x1UL << 6);
    REG32(PIO_PC_PUL0) = val;

    /* Soft reset SPI0 controller */
    REG32(SPI_GBL_CTL_REG) = SPI_GBL_RST;
    for (uint32_t i = 0; i < 10000U; i++) {
        if (!(REG32(SPI_GBL_CTL_REG) & SPI_GBL_RST)) {
            break;
        }
    }

    REG32(SPI_GBL_CTL_REG) = SPI_GBL_BUS_ENABLE | SPI_GBL_MASTER | SPI_GBL_TP;
    REG32(SPI_TFR_CTL_REG) = SPI_TFR_CS_MANUAL | SPI_TFR_CS_LEVEL; /* CS high */
    REG32(SPI_INT_CTL_REG) = 0;
    REG32(SPI_INT_STA_REG) = ~0UL;

    bsp_spi0_set_speed(speed_hz);
    /* Allow CS# high idle time (tSHSL) before first SPI command */
    bsp_udelay(50);
}

void bsp_spi0_cs(bool asserted)
{
    uint32_t reg = REG32(SPI_TFR_CTL_REG);
    reg |= SPI_TFR_CS_MANUAL;
    reg &= ~(0x3UL << 4); /* CS0 */
    if (asserted) {
        reg &= ~SPI_TFR_CS_LEVEL;
    } else {
        reg |= SPI_TFR_CS_LEVEL;
    }
    REG32(SPI_TFR_CTL_REG) = reg;
}

static int spi0_rx_only_fast(uint8_t *rxp, size_t len, bool dual_rx)
{
    uint32_t reg;
    size_t rx_rem = len;
    uint64_t deadline;

    if (len == 0U) {
        return 0;
    }
    if (len > 0x00FFFFFFUL) {
        return -1;
    }

    REG32(SPI_INT_STA_REG) = ~0UL;
    REG32(SPI_FIFO_CTL_REG) = SPI_FIFO_RF_RST | SPI_FIFO_TF_RST;
    for (uint32_t i = 0; i < 1000U; i++) {
        if (!(REG32(SPI_FIFO_CTL_REG) & (SPI_FIFO_RF_RST | SPI_FIFO_TF_RST))) {
            break;
        }
    }

    reg = REG32(SPI_TFR_CTL_REG) & ~SPI_TFR_DHB;
    REG32(SPI_TFR_CTL_REG) = reg;

    /* RX-only fast path (0008-spi-read-speedup + 0025-spi-sun6i-dual-rx):
     * TC=0 so the hardware clocks dummy cycles itself with zero TX FIFO stuffing,
     * TP (in GCR) stalls SCLK whenever RX FIFO fills, and DRM enables 2-bit RX. */
    REG32(SPI_BURST_CNT_REG) = (uint32_t)len & 0x00FFFFFFUL;
    REG32(SPI_XMIT_CNT_REG) = 0UL;
    REG32(SPI_BURST_CTL_CNT_REG) = dual_rx ? SPI_BCC_DRM : 0UL;
    REG32(SPI_TFR_CTL_REG) = reg | SPI_TFR_XCH;

    deadline = bsp_timer_get_us64() + 500000ULL;
    while (rx_rem > 0U) {
        uint32_t rf_cnt = REG32(SPI_FIFO_STA_REG) & 0xFFU;
        if (rf_cnt == 0U) {
            if (bsp_timer_get_us64() > deadline) {
                REG32(SPI_INT_STA_REG) = ~0UL;
                return -2;
            }
            continue;
        }
        if (rf_cnt > rx_rem) {
            rf_cnt = (uint32_t)rx_rem;
        }
        rx_rem -= rf_cnt;
        while (rf_cnt >= 4U) {
            rxp[0] = REG8(SPI_RXDATA_REG);
            rxp[1] = REG8(SPI_RXDATA_REG);
            rxp[2] = REG8(SPI_RXDATA_REG);
            rxp[3] = REG8(SPI_RXDATA_REG);
            rxp += 4;
            rf_cnt -= 4U;
        }
        while (rf_cnt-- > 0U) {
            *rxp++ = REG8(SPI_RXDATA_REG);
        }
    }

    while (!(REG32(SPI_INT_STA_REG) & SPI_INT_TC)) {
        if (bsp_timer_get_us64() > deadline) {
            REG32(SPI_INT_STA_REG) = ~0UL;
            return -2;
        }
    }
    REG32(SPI_INT_STA_REG) = ~0UL;
    return 0;
}

int bsp_spi0_xfer(const void *tx, void *rx, size_t len)
{
    if (tx == NULL && rx != NULL) {
        return spi0_rx_only_fast((uint8_t *)rx, len, false);
    }

    const uint8_t *txp = (const uint8_t *)tx;
    uint8_t *rxp = (uint8_t *)rx;
    size_t tx_rem = len;
    size_t rx_rem = len;
    uint32_t reg;
    uint64_t deadline;

    if (len == 0U) {
        return 0;
    }
    if (len > 0x00FFFFFFUL) {
        return -1;
    }

    REG32(SPI_INT_STA_REG) = ~0UL;
    REG32(SPI_FIFO_CTL_REG) = SPI_FIFO_RF_RST | SPI_FIFO_TF_RST;
    for (uint32_t i = 0; i < 1000U; i++) {
        if (!(REG32(SPI_FIFO_CTL_REG) & (SPI_FIFO_RF_RST | SPI_FIFO_TF_RST))) {
            break;
        }
    }

    reg = REG32(SPI_TFR_CTL_REG);
    if (rxp != NULL) {
        reg &= ~SPI_TFR_DHB;
    } else {
        reg |= SPI_TFR_DHB;
    }
    REG32(SPI_TFR_CTL_REG) = reg;

    REG32(SPI_BURST_CTL_CNT_REG) = (uint32_t)len & 0x00FFFFFFUL;
    REG32(SPI_BURST_CNT_REG) = (uint32_t)len & 0x00FFFFFFUL;
    REG32(SPI_XMIT_CNT_REG) = (uint32_t)len & 0x00FFFFFFUL;

    /* Pre-fill TX FIFO */
    while (tx_rem > 0U && ((REG32(SPI_FIFO_STA_REG) >> 16) & 0xFFU) < SPI0_FIFO_DEPTH) {
        REG8(SPI_TXDATA_REG) = txp ? *txp++ : 0xFFU;
        tx_rem--;
    }

    /* Trigger transfer */
    REG32(SPI_TFR_CTL_REG) = reg | SPI_TFR_XCH;

    deadline = bsp_timer_get_us64() + 500000ULL; /* 500 ms max */
    while (!(REG32(SPI_INT_STA_REG) & SPI_INT_TC) || (rxp != NULL && rx_rem > 0U)) {
        while (tx_rem > 0U) {
            uint32_t tf_cnt = (REG32(SPI_FIFO_STA_REG) >> 16) & 0xFFU;
            if (tf_cnt >= SPI0_FIFO_DEPTH) {
                break;
            }
            REG8(SPI_TXDATA_REG) = txp ? *txp++ : 0xFFU;
            tx_rem--;
        }

        if (rxp != NULL) {
            uint32_t rf_cnt = REG32(SPI_FIFO_STA_REG) & 0xFFU;
            while (rf_cnt-- > 0U && rx_rem > 0U) {
                *rxp++ = REG8(SPI_RXDATA_REG);
                rx_rem--;
            }
        }

        if (bsp_timer_get_us64() > deadline) {
            REG32(SPI_INT_STA_REG) = ~0UL;
            return -2;
        }
    }

    REG32(SPI_INT_STA_REG) = ~0UL;
    return 0;
}

int bsp_spi0_cmd_read(const uint8_t *cmd, size_t cmd_len, uint8_t *rx, size_t rx_len)
{
    int rc;

    bsp_spi0_cs(true);
    rc = bsp_spi0_xfer(cmd, NULL, cmd_len);
    if (rc == 0 && rx_len > 0U) {
        rc = spi0_rx_only_fast(rx, rx_len, false);
    }
    bsp_spi0_cs(false);
    return rc;
}

int bsp_spi0_cmd_read_dual(const uint8_t *cmd, size_t cmd_len, uint8_t *rx, size_t rx_len)
{
    int rc;

    bsp_spi0_cs(true);
    rc = bsp_spi0_xfer(cmd, NULL, cmd_len);
    if (rc == 0 && rx_len > 0U) {
        rc = spi0_rx_only_fast(rx, rx_len, true);
    }
    bsp_spi0_cs(false);
    return rc;
}

int bsp_spi0_cmd_write(const uint8_t *cmd, size_t cmd_len, const uint8_t *tx, size_t tx_len)
{
    int rc;

    bsp_spi0_cs(true);
    rc = bsp_spi0_xfer(cmd, NULL, cmd_len);
    if (rc == 0 && tx_len > 0U) {
        rc = bsp_spi0_xfer(tx, NULL, tx_len);
    }
    bsp_spi0_cs(false);
    return rc;
}
