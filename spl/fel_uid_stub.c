/*
 * Standalone Allwinner F1C100s / F1C200s (suniv) FEL SPI-NAND UID Probe Stub
 *
 * Linked at Allwinner F1C100s/F1C200s SRAM 0x00002000 for execution via BROM
 * FEL_RUN. Probes SPI0 SPI-NAND JEDEC ID and factory OTP Page 0x00 Unique ID
 * using the exact algorithm in `bsp/suniv/bsp_spinand.c` and `port/usb_service.c`,
 * computes the FNV-1a-32 hash used for `EP-0203-XXXXXXXX`, restores REG_CONFIG,
 * writes the 32-byte result mailbox at 0x00002F00, and returns cleanly to BROM.
 *
 * Result mailbox layout at 0x00002F00 (32 bytes, little-endian):
 *   +0x00: uint32_t magic        = 0x31444955 ("UID1" LE)
 *   +0x04: uint32_t flags        (bit0 = jedec_ok, bit1 = uid_ok)
 *   +0x08: uint8_t  jedec[4]     (4-byte JEDEC ID)
 *   +0x0C: uint32_t fnv1a32_hash (FNV-1a-32 of uid[0..15], 0 -> 0xA55A0203)
 *   +0x10: uint8_t  uid[16]      (16-byte factory OTP Unique ID)
 *
 * Reproducible build command (WSL / arm-none-eabi-gcc):
 *   cat > /tmp/fel_uid_stub.ld << 'EOF'
 *   SECTIONS {
 *     . = 0x00002000;
 *     .text : { *(.text.entry) *(.text*) *(.rodata*) }
 *     /DISCARD/ : { *(.ARM.*) *(.comment) *(.note*) }
 *   }
 *   EOF
 *   arm-none-eabi-gcc -mcpu=arm926ej-s -marm -Os -ffreestanding -nostdlib \
 *     -fno-builtin -fno-stack-protector -Iinclude -Ibsp/suniv \
 *     -T /tmp/fel_uid_stub.ld -Wl,-e,fel_uid_entry -Wl,--gc-sections \
 *     spl/fel_uid_stub.c -o /tmp/fel_uid_stub.elf
 *   arm-none-eabi-objcopy -O binary /tmp/fel_uid_stub.elf /tmp/fel_uid_stub.bin
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "suniv_regs.h"

#define FEL_UID_RESULT_ADDR     0x00002F00UL
#define FEL_UID_RESULT_MAGIC    0x31444955UL /* "UID1" LE */

#define REG8(addr)              (*(volatile uint8_t *)(uintptr_t)(addr))

/* Timer 1 (OSC24M) */
#define TMR_IRQ_EN_REG          (SUNIV_TIMER_BASE + 0x00UL)
#define TMR_CTL_REG(n)          (SUNIV_TIMER_BASE + 0x10UL + 0x10UL * (n))
#define TMR_INTVAL_REG(n)       (SUNIV_TIMER_BASE + 0x14UL + 0x10UL * (n))
#define TMR_CNTVAL_REG(n)       (SUNIV_TIMER_BASE + 0x18UL + 0x10UL * (n))

#define TMR_CTL_ENABLE          BIT(0)
#define TMR_CTL_RELOAD          BIT(1)
#define TMR_CTL_SRC_OSC24M      (1UL << 2)

/* CCU & PIO Port C (SPI0) */
#define CCU_BUS_CLK_GATING0     (SUNIV_CCU_BASE + 0x060UL)
#define CCU_BUS_CLK_GATING2     (SUNIV_CCU_BASE + 0x068UL)
#define CCU_BUS_SOFT_RST0       (SUNIV_CCU_BASE + 0x2C0UL)

#define PIO_PC_CFG0             (SUNIV_PIO_BASE + 0x48UL + 0x00UL)
#define PIO_PC_PUL0             (SUNIV_PIO_BASE + 0x48UL + 0x1CUL)

/* SPI0 controller registers */
#define SPI0_FIFO_DEPTH         64U

#define SPI_GBL_CTL_REG         (SUNIV_SPI0_BASE + 0x04UL)
#define SPI_TFR_CTL_REG         (SUNIV_SPI0_BASE + 0x08UL)
#define SPI_INT_CTL_REG         (SUNIV_SPI0_BASE + 0x10UL)
#define SPI_INT_STA_REG         (SUNIV_SPI0_BASE + 0x14UL)
#define SPI_FIFO_CTL_REG        (SUNIV_SPI0_BASE + 0x18UL)
#define SPI_FIFO_STA_REG        (SUNIV_SPI0_BASE + 0x1CUL)
#define SPI_CLK_CTL_REG         (SUNIV_SPI0_BASE + 0x24UL)
#define SPI_BURST_CNT_REG       (SUNIV_SPI0_BASE + 0x30UL)
#define SPI_XMIT_CNT_REG        (SUNIV_SPI0_BASE + 0x34UL)
#define SPI_BURST_CTL_CNT_REG   (SUNIV_SPI0_BASE + 0x38UL)
#define SPI_TXDATA_REG          (SUNIV_SPI0_BASE + 0x200UL)
#define SPI_RXDATA_REG          (SUNIV_SPI0_BASE + 0x300UL)

#define SPI_GBL_BUS_ENABLE      BIT(0)
#define SPI_GBL_MASTER          BIT(1)
#define SPI_GBL_TP              BIT(7)
#define SPI_GBL_RST             BIT(31)

#define SPI_TFR_CS_MANUAL       BIT(6)
#define SPI_TFR_CS_LEVEL        BIT(7)
#define SPI_TFR_DHB             BIT(8)
#define SPI_TFR_SDM             BIT(13)
#define SPI_TFR_XCH             BIT(31)

#define SPI_INT_TC              BIT(12)

#define SPI_FIFO_RF_RST         BIT(15)
#define SPI_FIFO_TF_RST         BIT(31)

/* SPI-NAND commands & registers */
#define CMD_RESET               0xFFU
#define CMD_GET_FEATURE         0x0FU
#define CMD_SET_FEATURE         0x1FU
#define CMD_READ_ID             0x9FU
#define CMD_PAGE_READ           0x13U
#define CMD_READ_FROM_CACHE     0x03U
#define CMD_DIE_SELECT          0xC2U

#define REG_CONFIG              0xB0U
#define REG_STATUS              0xC0U

#define CFG_OTP_ENABLE          0x40U
#define CFG_ECC_ENABLE          0x10U
#define CFG_WINBOND_BUF_READ    0x08U
#define STATUS_OIP              0x01U

static void fel_timer1_init(void)
{
    REG32(TMR_IRQ_EN_REG) &= ~BIT(1);
    REG32(TMR_CTL_REG(1)) = 0UL;
    REG32(TMR_INTVAL_REG(1)) = 0xFFFFFFFFUL;
    REG32(TMR_CTL_REG(1)) = TMR_CTL_ENABLE | TMR_CTL_RELOAD | TMR_CTL_SRC_OSC24M;
}

static inline uint32_t fel_timer1_now(void)
{
    return REG32(TMR_CNTVAL_REG(1));
}

static void bsp_udelay(uint32_t us)
{
    uint32_t target = us * 24U;
    uint32_t start = fel_timer1_now();
    while ((uint32_t)(start - fel_timer1_now()) < target) {
    }
}

static void fel_spi0_init(void)
{
    uint32_t val;

    /* Enable PIO and SPI0 bus clock, reset SPI0 */
    REG32(CCU_BUS_CLK_GATING2) |= BIT(19);
    REG32(CCU_BUS_CLK_GATING0) |= BIT(20);
    REG32(CCU_BUS_SOFT_RST0) &= ~BIT(20);
    bsp_udelay(10);
    REG32(CCU_BUS_SOFT_RST0) |= BIT(20);
    bsp_udelay(10);

    /* Configure PC0(CLK), PC1(CS), PC2(MISO), PC3(MOSI) to Function 2 (SPI0) */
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
    /* Fixed safe clock divider: DRS=1, CDR2=15 => AHB/32 (<= 6.25 MHz @ 200 MHz AHB) */
    REG32(SPI_CLK_CTL_REG) = (1UL << 12) | 15UL;
    REG32(SPI_TFR_CTL_REG) = SPI_TFR_CS_MANUAL | SPI_TFR_CS_LEVEL | SPI_TFR_SDM;
    REG32(SPI_INT_CTL_REG) = 0UL;
    REG32(SPI_INT_STA_REG) = ~0UL;

    bsp_udelay(50);
}

static void fel_spi0_cs(bool asserted)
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

static void fel_spi0_fifo_reset(void)
{
    REG32(SPI_INT_STA_REG) = ~0UL;
    REG32(SPI_FIFO_CTL_REG) = SPI_FIFO_RF_RST | SPI_FIFO_TF_RST;
    for (uint32_t i = 0; i < 1000U; i++) {
        if (!(REG32(SPI_FIFO_CTL_REG) & (SPI_FIFO_RF_RST | SPI_FIFO_TF_RST))) {
            break;
        }
    }
}

static int fel_spi0_tx(const uint8_t *tx, size_t len)
{
    size_t tx_rem = len;
    uint32_t reg;
    uint32_t start;
    const uint32_t timeout_ticks = 100000UL * 24UL; /* 100 ms */

    if (len == 0U) {
        return 0;
    }

    fel_spi0_fifo_reset();

    reg = REG32(SPI_TFR_CTL_REG) | SPI_TFR_DHB;
    REG32(SPI_TFR_CTL_REG) = reg;

    REG32(SPI_BURST_CTL_CNT_REG) = (uint32_t)len & 0x00FFFFFFUL;
    REG32(SPI_BURST_CNT_REG) = (uint32_t)len & 0x00FFFFFFUL;
    REG32(SPI_XMIT_CNT_REG) = (uint32_t)len & 0x00FFFFFFUL;

    while (tx_rem > 0U && ((REG32(SPI_FIFO_STA_REG) >> 16) & 0xFFU) < SPI0_FIFO_DEPTH) {
        REG8(SPI_TXDATA_REG) = *tx++;
        tx_rem--;
    }

    REG32(SPI_TFR_CTL_REG) = reg | SPI_TFR_XCH;

    start = fel_timer1_now();
    while (!(REG32(SPI_INT_STA_REG) & SPI_INT_TC)) {
        while (tx_rem > 0U) {
            uint32_t tf_cnt = (REG32(SPI_FIFO_STA_REG) >> 16) & 0xFFU;
            if (tf_cnt >= SPI0_FIFO_DEPTH) {
                break;
            }
            REG8(SPI_TXDATA_REG) = *tx++;
            tx_rem--;
        }
        if ((uint32_t)(start - fel_timer1_now()) >= timeout_ticks) {
            REG32(SPI_INT_STA_REG) = ~0UL;
            return -2;
        }
    }

    REG32(SPI_INT_STA_REG) = ~0UL;
    return 0;
}

static int fel_spi0_rx_only_fast(uint8_t *rxp, size_t len)
{
    uint32_t reg;
    size_t rx_rem = len;
    uint32_t start;
    const uint32_t timeout_ticks = 100000UL * 24UL; /* 100 ms */

    if (len == 0U) {
        return 0;
    }

    fel_spi0_fifo_reset();

    reg = REG32(SPI_TFR_CTL_REG) & ~SPI_TFR_DHB;
    REG32(SPI_TFR_CTL_REG) = reg;

    REG32(SPI_BURST_CNT_REG) = (uint32_t)len & 0x00FFFFFFUL;
    REG32(SPI_XMIT_CNT_REG) = 0UL;
    REG32(SPI_BURST_CTL_CNT_REG) = 0UL;
    REG32(SPI_TFR_CTL_REG) = reg | SPI_TFR_XCH;

    start = fel_timer1_now();
    while (rx_rem > 0U) {
        uint32_t rf_cnt = REG32(SPI_FIFO_STA_REG) & 0xFFU;
        if (rf_cnt == 0U) {
            if ((uint32_t)(start - fel_timer1_now()) >= timeout_ticks) {
                REG32(SPI_INT_STA_REG) = ~0UL;
                return -2;
            }
            continue;
        }
        if (rf_cnt > rx_rem) {
            rf_cnt = (uint32_t)rx_rem;
        }
        rx_rem -= rf_cnt;
        while (rf_cnt-- > 0U) {
            *rxp++ = REG8(SPI_RXDATA_REG);
        }
    }

    while (!(REG32(SPI_INT_STA_REG) & SPI_INT_TC)) {
        if ((uint32_t)(start - fel_timer1_now()) >= timeout_ticks) {
            REG32(SPI_INT_STA_REG) = ~0UL;
            return -2;
        }
    }
    REG32(SPI_INT_STA_REG) = ~0UL;
    return 0;
}

static int bsp_spi0_cmd_write(const uint8_t *cmd, size_t cmd_len)
{
    int rc;
    fel_spi0_cs(true);
    rc = fel_spi0_tx(cmd, cmd_len);
    fel_spi0_cs(false);
    return rc;
}

static int bsp_spi0_cmd_read(const uint8_t *cmd, size_t cmd_len, uint8_t *rx, size_t rx_len)
{
    int rc;
    fel_spi0_cs(true);
    rc = fel_spi0_tx(cmd, cmd_len);
    if (rc == 0 && rx_len > 0U) {
        rc = fel_spi0_rx_only_fast(rx, rx_len);
    }
    fel_spi0_cs(false);
    return rc;
}

static int spinand_get_feature(uint8_t reg, uint8_t *val)
{
    uint8_t cmd[2] = { CMD_GET_FEATURE, reg };
    return bsp_spi0_cmd_read(cmd, 2, val, 1);
}

static int spinand_set_feature(uint8_t reg, uint8_t val)
{
    uint8_t cmd[3] = { CMD_SET_FEATURE, reg, val };
    return bsp_spi0_cmd_write(cmd, 3);
}

static int spinand_wait_ready(uint32_t timeout_us)
{
    uint32_t target = timeout_us * 24U;
    uint32_t start = fel_timer1_now();
    uint8_t st = 0;

    for (;;) {
        int rc = spinand_get_feature(REG_STATUS, &st);
        if (rc != 0) {
            return rc;
        }
        if (!(st & STATUS_OIP)) {
            return 0;
        }
        if ((uint32_t)(start - fel_timer1_now()) >= target) {
            return -3;
        }
    }
}

static uint32_t fnv1a32(const uint8_t *data, size_t len)
{
    uint32_t h = 2166136261UL;
    for (size_t i = 0; i < len; i++) {
        h ^= data[i];
        h *= 16777619UL;
    }
    return h ? h : 0xA55A0203UL;
}

__attribute__((section(".text.entry"), used))
uint32_t fel_uid_entry(void)
{
    uint32_t flags = 0UL;
    uint8_t jedec[4] = { 0, 0, 0, 0 };
    uint8_t uid[16];
    uint32_t hash = 0UL;
    uint8_t rst_cmd = CMD_RESET;
    uint8_t id_cmd[2] = { CMD_READ_ID, 0x00U };

    for (size_t i = 0; i < sizeof(uid); i++) {
        uid[i] = 0U;
    }

    fel_timer1_init();

    /* Probe SPI-NAND JEDEC ID (2 attempts for resilience after warm BROM entry) */
    for (int attempt = 0; attempt < 2; attempt++) {
        fel_spi0_init();
        (void)spinand_wait_ready(20000U);

        if (bsp_spi0_cmd_write(&rst_cmd, 1) == 0) {
            bsp_udelay(2500);
            (void)spinand_wait_ready(50000U);
            jedec[0] = jedec[1] = jedec[2] = jedec[3] = 0U;
            if (bsp_spi0_cmd_read(id_cmd, 2, jedec, 4) == 0 &&
                jedec[0] != 0x00U && jedec[0] != 0xFFU) {
                flags |= 1UL;
                break;
            }
        }
        bsp_udelay(5000);
    }

    if (flags & 1UL) {
        /* Dual-die Winbond W25M02GV: select Die 0 before reading OTP Page 0x00 */
        if (jedec[0] == 0xEFU && jedec[1] == 0xABU && jedec[2] == 0x21U) {
            uint8_t die_cmd[2] = { CMD_DIE_SELECT, 0x00U };
            (void)bsp_spi0_cmd_write(die_cmd, 2);
        }

        bool is_macronix = (jedec[0] == 0xC2U);
        uint8_t orig_cfg = 0U;
        if (spinand_get_feature(REG_CONFIG, &orig_cfg) == 0) {
            uint8_t otp_cfg = (uint8_t)((orig_cfg | CFG_OTP_ENABLE) & (uint8_t)~CFG_ECC_ENABLE);
            if (!is_macronix) {
                otp_cfg |= CFG_WINBOND_BUF_READ;
            }
            if (spinand_set_feature(REG_CONFIG, otp_cfg) == 0) {
                uint8_t page_cmd[4] = { CMD_PAGE_READ, 0x00U, 0x00U, 0x00U };
                uint8_t cache_cmd[4] = { CMD_READ_FROM_CACHE, 0x00U, 0x00U, 0x00U };
                uint8_t raw[32];
                for (size_t i = 0; i < sizeof(raw); i++) {
                    raw[i] = 0U;
                }

                int rc = bsp_spi0_cmd_write(page_cmd, 4);
                if (rc == 0) {
                    rc = spinand_wait_ready(50000U);
                }
                if (rc == 0) {
                    rc = bsp_spi0_cmd_read(cache_cmd, 4, raw, sizeof(raw));
                }

                /* Unconditionally restore REG_CONFIG regardless of read success */
                (void)spinand_set_feature(REG_CONFIG, orig_cfg);

                if (rc == 0) {
                    bool valid = true;
                    bool all_zero = true;
                    bool all_ff = true;
                    for (size_t i = 0; i < 16U; i++) {
                        if ((uint8_t)(raw[i] ^ raw[16U + i]) != 0xFFU) {
                            valid = false;
                            break;
                        }
                        if (raw[i] != 0x00U) all_zero = false;
                        if (raw[i] != 0xFFU) all_ff = false;
                    }
                    if (valid && !all_zero && !all_ff) {
                        for (size_t i = 0; i < 16U; i++) {
                            uid[i] = raw[i];
                        }
                        hash = fnv1a32(uid, 16U);
                        flags |= 2UL;
                    }
                }
            }
        }
    }

    volatile uint32_t *res = (volatile uint32_t *)(uintptr_t)FEL_UID_RESULT_ADDR;
    res[0] = FEL_UID_RESULT_MAGIC;
    res[1] = flags;
    res[2] = ((uint32_t)jedec[0]) |
             ((uint32_t)jedec[1] << 8) |
             ((uint32_t)jedec[2] << 16) |
             ((uint32_t)jedec[3] << 24);
    res[3] = hash;

    volatile uint8_t *uid_out = (volatile uint8_t *)(uintptr_t)(FEL_UID_RESULT_ADDR + 0x10UL);
    for (size_t i = 0; i < 16U; i++) {
        uid_out[i] = uid[i];
    }

    return flags;
}
