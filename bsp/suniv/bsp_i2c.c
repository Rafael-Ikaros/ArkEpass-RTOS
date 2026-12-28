#include "bsp_i2c.h"
#include "bsp_ccu.h"
#include "bsp_timer.h"
#include "suniv_regs.h"

/* Allwinner F1C200s TWI0 (mv64xxx-compatible) @ 0x01C27000 */
#define TWI0_BASE     0x01C27000UL
#define TWI_ADDR      (TWI0_BASE + 0x00UL)
#define TWI_XADDR     (TWI0_BASE + 0x04UL)
#define TWI_DATA      (TWI0_BASE + 0x08UL)
#define TWI_CNTR      (TWI0_BASE + 0x0CUL)
#define TWI_STAT      (TWI0_BASE + 0x10UL)
#define TWI_CCR       (TWI0_BASE + 0x14UL)
#define TWI_SRST      (TWI0_BASE + 0x18UL)
#define TWI_EFR       (TWI0_BASE + 0x1CUL)
#define TWI_LCR       (TWI0_BASE + 0x20UL)

#define TWI_CNTR_INT_EN   BIT(7)
#define TWI_CNTR_BUS_EN   BIT(6)
#define TWI_CNTR_M_STA    BIT(5)
#define TWI_CNTR_M_STP    BIT(4)
#define TWI_CNTR_INT_FLAG BIT(3)
#define TWI_CNTR_A_ACK    BIT(2)

#define TWI_STAT_START       0x08U
#define TWI_STAT_RSTART      0x10U
#define TWI_STAT_SLAW_ACK    0x18U
#define TWI_STAT_DATA_TX_ACK 0x28U
#define TWI_STAT_SLAR_ACK    0x40U
#define TWI_STAT_DATA_RX_ACK 0x50U
#define TWI_STAT_DATA_RX_NAK 0x58U

#define CARDKB_I2C_ADDR 0x5FU

static bool s_i2c0_ready = false;
static bool s_cardkb_present = false;

static void gpio_set_pd_cfg(uint32_t pin, uint32_t func)
{
    uint32_t reg_addr = SUNIV_PIO_BASE + 3U * 0x24U + (pin / 8U) * 4U;
    uint32_t shift = (pin % 8U) * 4U;
    uint32_t v = REG32(reg_addr);
    v &= ~(0xFUL << shift);
    v |= ((func & 0x7U) << shift);
    REG32(reg_addr) = v;

    /* Enable pull-up (1) on PD pin */
    uint32_t pull_addr = SUNIV_PIO_BASE + 3U * 0x24U + 0x1CU + (pin / 16U) * 4U;
    uint32_t pshift = (pin % 16U) * 2U;
    uint32_t pv = REG32(pull_addr);
    pv &= ~(0x3UL << pshift);
    pv |= (1UL << pshift);
    REG32(pull_addr) = pv;
}

static int twi_wait_int(uint32_t timeout_us)
{
    uint64_t deadline = bsp_timer_get_us64() + timeout_us;
    while (!(REG32(TWI_CNTR) & TWI_CNTR_INT_FLAG)) {
        if (bsp_timer_get_us64() >= deadline) {
            return -1;
        }
    }
    return 0;
}

static void twi_send_stop(void)
{
    REG32(TWI_CNTR) = TWI_CNTR_BUS_EN | TWI_CNTR_M_STP | TWI_CNTR_INT_FLAG;
    uint64_t deadline = bsp_timer_get_us64() + 1000U;
    while ((REG32(TWI_CNTR) & TWI_CNTR_M_STP) && bsp_timer_get_us64() < deadline) {
    }
}

void bsp_i2c0_init(uint32_t bus_hz)
{
    if (bus_hz == 0U) {
        bus_hz = 100000U;
    }

    /* PD0 = TWI0_SCK (mux 3), PD12 = TWI0_SDA (mux 3) */
    gpio_set_pd_cfg(0U, 3U);
    gpio_set_pd_cfg(12U, 3U);

    /* Un-gate APB clock + deassert reset for TWI0 (bit 16 in CCU_BUS_CLK_GATING2 & SOFT_RST2) */
    REG32(SUNIV_CCU_BASE + 0x068UL) |= BIT(16);
    REG32(SUNIV_CCU_BASE + 0x2D0UL) |= BIT(16);

    /* Soft reset TWI0 */
    REG32(TWI_SRST) = 1U;
    uint64_t deadline = bsp_timer_get_us64() + 5000U;
    while ((REG32(TWI_SRST) & 1U) && bsp_timer_get_us64() < deadline) {
    }

    /* Configure clock: F_scl = APB / (10 * (M + 1) * 2^N) */
    uint32_t apb = bsp_ccu_get_apb_hz();
    uint32_t best_m = 15U, best_n = 7U;
    for (uint32_t n = 0; n <= 7U; n++) {
        for (uint32_t m = 0; m <= 15U; m++) {
            uint32_t f = apb / (10U * (m + 1U) * (1U << n));
            if (f <= bus_hz) {
                best_m = m;
                best_n = n;
                goto found_clk;
            }
        }
    }
found_clk:
    REG32(TWI_CCR)  = (best_m << 3) | best_n;
    REG32(TWI_EFR)  = 0U;
    REG32(TWI_CNTR) = TWI_CNTR_BUS_EN;

    s_i2c0_ready = true;
}

int bsp_i2c0_read(uint8_t addr7, uint8_t *buf, size_t len)
{
    if (!s_i2c0_ready || !buf || len == 0U) {
        return -1;
    }

    /* Send START */
    REG32(TWI_CNTR) = TWI_CNTR_BUS_EN | TWI_CNTR_M_STA | TWI_CNTR_INT_FLAG;
    if (twi_wait_int(2000U) != 0) {
        twi_send_stop();
        return -2;
    }
    uint32_t st = REG32(TWI_STAT) & 0xFFU;
    if (st != TWI_STAT_START && st != TWI_STAT_RSTART) {
        twi_send_stop();
        return -3;
    }

    /* Send SLA+R */
    REG32(TWI_DATA) = ((uint32_t)addr7 << 1) | 1U;
    REG32(TWI_CNTR) = TWI_CNTR_BUS_EN | TWI_CNTR_INT_FLAG;
    if (twi_wait_int(2000U) != 0 || (REG32(TWI_STAT) & 0xFFU) != TWI_STAT_SLAR_ACK) {
        twi_send_stop();
        return -4;
    }

    for (size_t i = 0; i < len; i++) {
        uint32_t ack = (i + 1U < len) ? TWI_CNTR_A_ACK : 0U;
        REG32(TWI_CNTR) = TWI_CNTR_BUS_EN | TWI_CNTR_INT_FLAG | ack;
        if (twi_wait_int(2000U) != 0) {
            twi_send_stop();
            return -5;
        }
        st = REG32(TWI_STAT) & 0xFFU;
        if (st != TWI_STAT_DATA_RX_ACK && st != TWI_STAT_DATA_RX_NAK) {
            twi_send_stop();
            return -6;
        }
        buf[i] = (uint8_t)(REG32(TWI_DATA) & 0xFFU);
    }

    twi_send_stop();
    return 0;
}

int bsp_i2c0_write(uint8_t addr7, const uint8_t *buf, size_t len)
{
    if (!s_i2c0_ready || (!buf && len > 0U)) {
        return -1;
    }

    REG32(TWI_CNTR) = TWI_CNTR_BUS_EN | TWI_CNTR_M_STA | TWI_CNTR_INT_FLAG;
    if (twi_wait_int(2000U) != 0) {
        twi_send_stop();
        return -2;
    }
    uint32_t st = REG32(TWI_STAT) & 0xFFU;
    if (st != TWI_STAT_START && st != TWI_STAT_RSTART) {
        twi_send_stop();
        return -3;
    }

    REG32(TWI_DATA) = ((uint32_t)addr7 << 1);
    REG32(TWI_CNTR) = TWI_CNTR_BUS_EN | TWI_CNTR_INT_FLAG;
    if (twi_wait_int(2000U) != 0 || (REG32(TWI_STAT) & 0xFFU) != TWI_STAT_SLAW_ACK) {
        twi_send_stop();
        return -4;
    }

    for (size_t i = 0; i < len; i++) {
        REG32(TWI_DATA) = buf[i];
        REG32(TWI_CNTR) = TWI_CNTR_BUS_EN | TWI_CNTR_INT_FLAG;
        if (twi_wait_int(2000U) != 0 || (REG32(TWI_STAT) & 0xFFU) != TWI_STAT_DATA_TX_ACK) {
            twi_send_stop();
            return -5;
        }
    }

    twi_send_stop();
    return 0;
}

int bsp_i2c0_write_read(uint8_t addr7, const uint8_t *tx, size_t tx_len,
                        uint8_t *rx, size_t rx_len)
{
    if (!s_i2c0_ready || (!tx && tx_len > 0U) || !rx || rx_len == 0U) {
        return -1;
    }

    /* 1. START */
    REG32(TWI_CNTR) = TWI_CNTR_BUS_EN | TWI_CNTR_M_STA | TWI_CNTR_INT_FLAG;
    if (twi_wait_int(2000U) != 0) {
        twi_send_stop();
        return -2;
    }
    uint32_t st = REG32(TWI_STAT) & 0xFFU;
    if (st != TWI_STAT_START && st != TWI_STAT_RSTART) {
        twi_send_stop();
        return -3;
    }

    /* 2. SLA+W */
    REG32(TWI_DATA) = ((uint32_t)addr7 << 1);
    REG32(TWI_CNTR) = TWI_CNTR_BUS_EN | TWI_CNTR_INT_FLAG;
    if (twi_wait_int(2000U) != 0 || (REG32(TWI_STAT) & 0xFFU) != TWI_STAT_SLAW_ACK) {
        twi_send_stop();
        return -4;
    }

    /* 3. Write register / block address bytes */
    for (size_t i = 0; i < tx_len; i++) {
        REG32(TWI_DATA) = tx[i];
        REG32(TWI_CNTR) = TWI_CNTR_BUS_EN | TWI_CNTR_INT_FLAG;
        if (twi_wait_int(2000U) != 0 || (REG32(TWI_STAT) & 0xFFU) != TWI_STAT_DATA_TX_ACK) {
            twi_send_stop();
            return -5;
        }
    }

    /* 4. Repeated-START */
    REG32(TWI_CNTR) = TWI_CNTR_BUS_EN | TWI_CNTR_M_STA | TWI_CNTR_INT_FLAG;
    if (twi_wait_int(2000U) != 0) {
        twi_send_stop();
        return -6;
    }
    st = REG32(TWI_STAT) & 0xFFU;
    if (st != TWI_STAT_RSTART && st != TWI_STAT_START) {
        twi_send_stop();
        return -7;
    }

    /* 5. SLA+R */
    REG32(TWI_DATA) = ((uint32_t)addr7 << 1) | 1U;
    REG32(TWI_CNTR) = TWI_CNTR_BUS_EN | TWI_CNTR_INT_FLAG;
    if (twi_wait_int(2000U) != 0 || (REG32(TWI_STAT) & 0xFFU) != TWI_STAT_SLAR_ACK) {
        twi_send_stop();
        return -8;
    }

    /* 6. Read rx[] bytes (ACK all except last byte) */
    for (size_t i = 0; i < rx_len; i++) {
        uint32_t ack = (i + 1U < rx_len) ? TWI_CNTR_A_ACK : 0U;
        REG32(TWI_CNTR) = TWI_CNTR_BUS_EN | TWI_CNTR_INT_FLAG | ack;
        if (twi_wait_int(2000U) != 0) {
            twi_send_stop();
            return -9;
        }
        st = REG32(TWI_STAT) & 0xFFU;
        if (st != TWI_STAT_DATA_RX_ACK && st != TWI_STAT_DATA_RX_NAK) {
            twi_send_stop();
            return -10;
        }
        rx[i] = (uint8_t)(REG32(TWI_DATA) & 0xFFU);
    }

    /* 7. STOP */
    twi_send_stop();
    return 0;
}

bool bsp_cardkb_probe(void)
{
    if (!s_i2c0_ready) {
        bsp_i2c0_init(100000U);
    }
    uint8_t dummy = 0;
    s_cardkb_present = (bsp_i2c0_read(CARDKB_I2C_ADDR, &dummy, 1U) == 0);
    return s_cardkb_present;
}

uint8_t bsp_cardkb_read_key(void)
{
    if (!s_cardkb_present) {
        return 0U;
    }
    uint8_t ch = 0;
    if (bsp_i2c0_read(CARDKB_I2C_ADDR, &ch, 1U) != 0) {
        return 0U;
    }
    return ch;
}
