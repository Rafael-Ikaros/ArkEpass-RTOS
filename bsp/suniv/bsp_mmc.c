#include <string.h>
#ifndef EPASS_SPL_BUILD
#include <stdio.h>
#endif
#include "bsp_mmc.h"
#include "bsp_ccu.h"
#include "bsp_timer.h"
#include "suniv_regs.h"
#if !defined(EPASS_SPL_BUILD) && !defined(EPASS_HOST_TEST)
#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"
#endif

#define CCU_BUS_CLK_GATING0     (SUNIV_CCU_BASE + 0x060)
#define CCU_MMC0_CLK_REG        (SUNIV_CCU_BASE + 0x088)
#define CCU_BUS_SOFT_RST0       (SUNIV_CCU_BASE + 0x2C0)

/* Port F (index 5): base = PIO + 5 * 0x24 = PIO + 0xB4 */
#define PIO_PF_CFG0             (SUNIV_PIO_BASE + 0xB4 + 0x00)
#define PIO_PF_DRV0             (SUNIV_PIO_BASE + 0xB4 + 0x14)
#define PIO_PF_PUL0             (SUNIV_PIO_BASE + 0xB4 + 0x1C)

/* Suniv MMC0 registers (CONFIG_SUNXI_GEN_SUN6I=y -> FIFO at 0x200) */
#define MMC_GCTRL               (SUNIV_MMC0_BASE + 0x00)
#define MMC_CLKCR               (SUNIV_MMC0_BASE + 0x04)
#define MMC_TIMEOUT             (SUNIV_MMC0_BASE + 0x08)
#define MMC_WIDTH               (SUNIV_MMC0_BASE + 0x0C)
#define MMC_BLKSZ               (SUNIV_MMC0_BASE + 0x10)
#define MMC_BYTECNT             (SUNIV_MMC0_BASE + 0x14)
#define MMC_CMD                 (SUNIV_MMC0_BASE + 0x18)
#define MMC_ARG                 (SUNIV_MMC0_BASE + 0x1C)
#define MMC_RESP0               (SUNIV_MMC0_BASE + 0x20)
#define MMC_RESP1               (SUNIV_MMC0_BASE + 0x24)
#define MMC_RESP2               (SUNIV_MMC0_BASE + 0x28)
#define MMC_RESP3               (SUNIV_MMC0_BASE + 0x2C)
#define MMC_IMASK               (SUNIV_MMC0_BASE + 0x30)
#define MMC_RINT                (SUNIV_MMC0_BASE + 0x38)
#define MMC_STATUS              (SUNIV_MMC0_BASE + 0x3C)
#define MMC_FTRGL               (SUNIV_MMC0_BASE + 0x40)
#define MMC_FIFO                (SUNIV_MMC0_BASE + 0x200)

#define MMC_GCTRL_SOFT_RST      BIT(0)
#define MMC_GCTRL_FIFO_RST      BIT(1)
#define MMC_GCTRL_DMA_RST       BIT(2)
#define MMC_GCTRL_RESET         (MMC_GCTRL_SOFT_RST | MMC_GCTRL_FIFO_RST | MMC_GCTRL_DMA_RST)
#define MMC_GCTRL_AHB_ACCESS    BIT(31)

#define MMC_CLK_ENABLE          BIT(16)
#define MMC_CLK_DIV_MASK        0xFFUL

#define MMC_CMD_RESP_EXPIRE     BIT(6)
#define MMC_CMD_LONG_RESP       BIT(7)
#define MMC_CMD_CHK_CRC         BIT(8)
#define MMC_CMD_DATA_EXPIRE     BIT(9)
#define MMC_CMD_WRITE           BIT(10)
#define MMC_CMD_AUTO_STOP       BIT(12)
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
#define MMC_RINT_VCHG_DONE      BIT(10)
#define MMC_RINT_FIFO_ERR       BIT(11)
#define MMC_RINT_HLOCK          BIT(12)
#define MMC_RINT_SBIT_ERR       BIT(13)
#define MMC_RINT_ACD            BIT(14)
#define MMC_RINT_EBIT_ERR       BIT(15)
#define MMC_RINT_ERR_BITS       (MMC_RINT_RESP_ERR | MMC_RINT_RCRC_ERR | MMC_RINT_DCRC_ERR | \
                                 MMC_RINT_RTO | MMC_RINT_DTO | MMC_RINT_VCHG_DONE | \
                                 MMC_RINT_FIFO_ERR | MMC_RINT_HLOCK | MMC_RINT_SBIT_ERR | \
                                 MMC_RINT_EBIT_ERR)

#define MMC_STATUS_FIFO_EMPTY   BIT(2)
#define MMC_STATUS_FIFO_FULL    BIT(3)
#define MMC_STATUS_CARD_BUSY    BIT(9)

#define MMC_RSP_NONE            0U
#define MMC_RSP_PRESENT         BIT(0)
#define MMC_RSP_136             BIT(1)
#define MMC_RSP_CRC             BIT(2)
#define MMC_RSP_BUSY            BIT(3)

#define MMC_RSP_R1              (MMC_RSP_PRESENT | MMC_RSP_CRC)
#define MMC_RSP_R1B             (MMC_RSP_PRESENT | MMC_RSP_CRC | MMC_RSP_BUSY)
#define MMC_RSP_R2              (MMC_RSP_PRESENT | MMC_RSP_136 | MMC_RSP_CRC)
#define MMC_RSP_R3              (MMC_RSP_PRESENT)
#define MMC_RSP_R6              (MMC_RSP_PRESENT | MMC_RSP_CRC)
#define MMC_RSP_R7              (MMC_RSP_PRESENT | MMC_RSP_CRC)

static mmc_card_info_t s_card;

#if !defined(EPASS_SPL_BUILD) && !defined(EPASS_HOST_TEST)
static SemaphoreHandle_t s_mmc_mtx = NULL;

static void mmc_lock(void)
{
    if (xTaskGetSchedulerState() != taskSCHEDULER_RUNNING) {
        return;
    }
    if (s_mmc_mtx == NULL) {
        taskENTER_CRITICAL();
        if (s_mmc_mtx == NULL) {
            s_mmc_mtx = xSemaphoreCreateMutex();
        }
        taskEXIT_CRITICAL();
    }
    if (s_mmc_mtx != NULL) {
        (void)xSemaphoreTake(s_mmc_mtx, portMAX_DELAY);
    }
}

static void mmc_unlock(void)
{
    if (s_mmc_mtx != NULL && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
        (void)xSemaphoreGive(s_mmc_mtx);
    }
}
#else
static inline void mmc_lock(void) {}
static inline void mmc_unlock(void) {}
#endif

static int mmc_set_mod_clk(uint32_t hz)
{
    uint32_t pll_sel;
    uint32_t pll_hz;
    uint32_t div;
    uint32_t n = 0;
    uint32_t oclk_dly = 0;
    uint32_t sclk_dly = 0;

    if (hz <= 24000000UL) {
        pll_sel = 0; /* osc24M */
        pll_hz = SUNIV_OSC24M_HZ;
    } else {
        pll_sel = 1; /* pll-periph */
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
        /* When div==1 (e.g. OSC24M / 1 = 24 MHz), suniv phase shifter has no
         * sub-cycle taps: writing sclk_dly=5 corrupts RX sampling (RESP_ERR/RTO). */
        oclk_dly = 0;
        sclk_dly = 0;
    } else if (hz <= 25000000UL) {
        oclk_dly = 0;
        sclk_dly = (div > 5U) ? 5U : (div - 1U);
    } else {
        oclk_dly = (div > 3U) ? 3U : (div - 1U);
        sclk_dly = (div > 4U) ? 4U : (div - 1U);
    }

    REG32(CCU_MMC0_CLK_REG) = BIT(31) | (pll_sel << 24) | (sclk_dly << 20) |
                              (n << 16) | (oclk_dly << 8) | ((div - 1U) & 0x0FU);
    s_card.clock_hz = pll_hz / ((1UL << n) * div);
    return 0;
}

static int mmc_update_clk(void)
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

static int mmc_set_clock(uint32_t hz)
{
    uint32_t rval = REG32(MMC_CLKCR);

    rval &= ~MMC_CLK_ENABLE;
    REG32(MMC_CLKCR) = rval;
    if (mmc_update_clk() != 0) {
        return -1;
    }

    if (mmc_set_mod_clk(hz) != 0) {
        return -1;
    }

    rval &= ~MMC_CLK_DIV_MASK;
    rval |= MMC_CLK_ENABLE;
    REG32(MMC_CLKCR) = rval;
    return mmc_update_clk();
}

static int mmc_wait_rint(uint32_t done_bit, uint32_t timeout_ms)
{
    uint64_t deadline = bsp_timer_get_us64() + (uint64_t)timeout_ms * 1000ULL;
    uint32_t st;

    for (;;) {
        st = REG32(MMC_RINT);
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

static int mmc_xfer_cpu(uint32_t *buf, uint32_t words, bool reading)
{
    uint32_t status_bit = reading ? MMC_STATUS_FIFO_EMPTY : MMC_STATUS_FIFO_FULL;
    uint64_t deadline = bsp_timer_get_us64() + 2000000ULL;

    REG32(MMC_GCTRL) |= MMC_GCTRL_AHB_ACCESS;
    for (uint32_t i = 0; i < words; i++) {
        while (REG32(MMC_STATUS) & status_bit) {
            if (REG32(MMC_RINT) & MMC_RINT_ERR_BITS) {
                return -2;
            }
            if (bsp_timer_get_us64() > deadline) {
                return -3;
            }
        }
        if (reading) {
            buf[i] = REG32(MMC_FIFO);
        } else {
            REG32(MMC_FIFO) = buf[i];
        }
    }
    return 0;
}

static int mmc_send_cmd(uint32_t cmdidx, uint32_t arg, uint32_t rsp_flags,
                        uint32_t *resp, void *data_buf, uint32_t blocks, bool is_write)
{
    uint32_t cmdval = MMC_CMD_START | (cmdidx & 0x3FU);
    int err = 0;

    if (cmdidx == 0U) {
        cmdval |= MMC_CMD_SEND_INIT_SEQ;
    }
    if (rsp_flags & MMC_RSP_PRESENT) {
        cmdval |= MMC_CMD_RESP_EXPIRE;
    }
    if (rsp_flags & MMC_RSP_136) {
        cmdval |= MMC_CMD_LONG_RESP;
    }
    if (rsp_flags & MMC_RSP_CRC) {
        cmdval |= MMC_CMD_CHK_CRC;
    }

    REG32(MMC_RINT) = 0xFFFFFFFFUL;
    REG32(MMC_ARG) = arg;

    if (blocks > 0U && data_buf != NULL) {
        if (((uintptr_t)data_buf & 3U) != 0U) {
            return -4;
        }
        cmdval |= MMC_CMD_DATA_EXPIRE | MMC_CMD_WAIT_PRE_OVER;
        if (is_write) {
            cmdval |= MMC_CMD_WRITE;
        }
        if (blocks > 1U) {
            cmdval |= MMC_CMD_AUTO_STOP;
        }
        REG32(MMC_BLKSZ) = 512U;
        REG32(MMC_BYTECNT) = blocks * 512U;
        REG32(MMC_CMD) = cmdval;

        err = mmc_xfer_cpu((uint32_t *)data_buf, blocks * 128U, !is_write);
        if (err != 0) {
            goto out;
        }
    } else {
        REG32(MMC_CMD) = cmdval;
    }

    err = mmc_wait_rint(MMC_RINT_CMD_DONE, 500U);
    if (err != 0) {
        goto out;
    }

    if (blocks > 0U && data_buf != NULL) {
        err = mmc_wait_rint(blocks > 1U ? MMC_RINT_ACD : MMC_RINT_DATA_OVER, 2000U);
        if (err != 0) {
            goto out;
        }
    }

    if (rsp_flags & MMC_RSP_BUSY) {
        uint64_t deadline = bsp_timer_get_us64() + 2000000ULL;
        while (REG32(MMC_STATUS) & MMC_STATUS_CARD_BUSY) {
            if (bsp_timer_get_us64() > deadline) {
                err = -3;
                goto out;
            }
        }
    }

    if (resp != NULL) {
        if (rsp_flags & MMC_RSP_136) {
            resp[0] = REG32(MMC_RESP3);
            resp[1] = REG32(MMC_RESP2);
            resp[2] = REG32(MMC_RESP1);
            resp[3] = REG32(MMC_RESP0);
        } else if (rsp_flags & MMC_RSP_PRESENT) {
            resp[0] = REG32(MMC_RESP0);
        }
    }

out:
    if (err != 0) {
#ifndef EPASS_SPL_BUILD
        printf("[mmc] cmd=%lu blk=%lu err=%d rint=0x%08lx st=0x%08lx clk=0x%08lx\n",
               (unsigned long)cmdidx, (unsigned long)blocks, err,
               (unsigned long)REG32(MMC_RINT), (unsigned long)REG32(MMC_STATUS),
               (unsigned long)REG32(CCU_MMC0_CLK_REG));
#endif
        REG32(MMC_GCTRL) = MMC_GCTRL_RESET;
        bsp_udelay(1000);
        mmc_update_clk();
    }
    REG32(MMC_RINT) = 0xFFFFFFFFUL;
    REG32(MMC_GCTRL) |= MMC_GCTRL_FIFO_RST;
    return err;
}

static int mmc_send_acmd(uint32_t rca, uint32_t acmd, uint32_t arg, uint32_t rsp_flags, uint32_t *resp)
{
    uint32_t r1 = 0;
    int rc = mmc_send_cmd(55U, rca << 16, MMC_RSP_R1, &r1, NULL, 0, false);
    if (rc != 0) {
        return rc;
    }
    return mmc_send_cmd(acmd, arg, rsp_flags, resp, NULL, 0, false);
}

static uint32_t csd_extract_bits(const uint32_t csd[4], int start_bit, int width)
{
    /* csd[0] = bits [127:96], csd[3] = bits [31:0] */
    uint32_t val = 0;
    for (int i = 0; i < width; i++) {
        int bit = start_bit + i;
        int word = 3 - (bit / 32);
        int off = bit % 32;
        if ((csd[word] >> off) & 1U) {
            val |= (1UL << i);
        }
    }
    return val;
}

static int bsp_mmc_init_locked(void)
{
    uint32_t val;
    uint32_t resp[4] = {0};
    uint32_t ocr = 0;
    uint64_t deadline;
    int rc;

    memset(&s_card, 0, sizeof(s_card));

    /* Enable PIO and MMC0 bus clock, reset MMC0 */
    REG32(SUNIV_CCU_BASE + 0x068) |= BIT(19);
    REG32(CCU_BUS_CLK_GATING0) |= BIT(8);
    REG32(CCU_BUS_SOFT_RST0) &= ~BIT(8);
    bsp_udelay(10);
    REG32(CCU_BUS_SOFT_RST0) |= BIT(8);
    bsp_udelay(10);

    /* Enable MMC0 module clock BEFORE resetting controller or calling mmc_update_clk()!
     * On suniv/sun6i, MMC_CMD_UPCLK_ONLY stalls forever if CCU_MMC0_CLK_REG BIT(31) is 0. */
    if (mmc_set_mod_clk(24000000UL) != 0) {
        return -1;
    }
    bsp_udelay(10);

    /* Configure PF0..PF5 to function 2 (MMC0) with pull-up & drive level 2 */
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

    /* Reset controller and wait for reset bits to self-clear */
    REG32(MMC_GCTRL) = MMC_GCTRL_RESET;
    deadline = bsp_timer_get_us64() + 10000ULL;
    while (REG32(MMC_GCTRL) & MMC_GCTRL_RESET) {
        if (bsp_timer_get_us64() > deadline) {
            break;
        }
    }
    REG32(MMC_TIMEOUT) = 0xFFFFFFFFUL;
    REG32(MMC_IMASK) = 0;
    REG32(MMC_RINT) = 0xFFFFFFFFUL;
    REG32(MMC_FTRGL) = 0x20070008UL;
    REG32(MMC_WIDTH) = 0; /* 1-bit initially */

    if (mmc_set_clock(400000UL) != 0) {
        return -1;
    }
    bsp_mdelay(2);

    /* CMD0: GO_IDLE_STATE */
    rc = mmc_send_cmd(0U, 0, MMC_RSP_NONE, NULL, NULL, 0, false);
    if (rc != 0) {
        return -2;
    }
    bsp_mdelay(1);

    /* CMD8: SEND_IF_COND (2.7-3.6V, check pattern 0xAA) */
    rc = mmc_send_cmd(8U, 0x000001AAUL, MMC_RSP_R7, resp, NULL, 0, false);
    if (rc == 0 && (resp[0] & 0xFFU) == 0xAAU) {
        s_card.sd_v2 = true;
    } else {
        s_card.sd_v2 = false;
        mmc_send_cmd(0U, 0, MMC_RSP_NONE, NULL, NULL, 0, false);
    }

    /* ACMD41: SD_SEND_OP_COND */
    deadline = bsp_timer_get_us64() + 1500000ULL;
    for (;;) {
        uint32_t arg = 0x00FF8000UL | (s_card.sd_v2 ? (1UL << 30) : 0UL);
        rc = mmc_send_acmd(0U, 41U, arg, MMC_RSP_R3, &ocr);
        if (rc != 0) {
            return -3; /* No SD card in slot */
        }
        if (ocr & BIT(31)) {
            break;
        }
        if (bsp_timer_get_us64() > deadline) {
            return -4;
        }
        bsp_mdelay(10);
    }
    s_card.ocr = ocr;
    s_card.high_capacity = ((ocr & BIT(30)) != 0U);

    /* CMD2: ALL_SEND_CID */
    rc = mmc_send_cmd(2U, 0, MMC_RSP_R2, s_card.cid, NULL, 0, false);
    if (rc != 0) {
        return -5;
    }

    /* CMD3: SEND_RELATIVE_ADDR */
    rc = mmc_send_cmd(3U, 0, MMC_RSP_R6, resp, NULL, 0, false);
    if (rc != 0) {
        return -6;
    }
    s_card.rca = (resp[0] >> 16) & 0xFFFFU;

    /* CMD9: SEND_CSD */
    rc = mmc_send_cmd(9U, s_card.rca << 16, MMC_RSP_R2, s_card.csd, NULL, 0, false);
    if (rc != 0) {
        return -7;
    }

    uint32_t csd_struct = csd_extract_bits(s_card.csd, 126, 2);
    if (csd_struct == 1U) {
        uint32_t c_size = csd_extract_bits(s_card.csd, 48, 22);
        s_card.capacity_bytes = ((uint64_t)(c_size + 1U)) * 512ULL * 1024ULL;
        s_card.sector_count = (uint32_t)(s_card.capacity_bytes / 512ULL);
    } else {
        uint32_t read_bl_len = csd_extract_bits(s_card.csd, 80, 4);
        uint32_t c_size = csd_extract_bits(s_card.csd, 62, 12);
        uint32_t c_size_mult = csd_extract_bits(s_card.csd, 47, 3);
        uint64_t blocknr = (uint64_t)(c_size + 1U) << (c_size_mult + 2U);
        s_card.capacity_bytes = blocknr << read_bl_len;
        s_card.sector_count = (uint32_t)(s_card.capacity_bytes / 512ULL);
    }

    /* CMD7: SELECT_CARD */
    rc = mmc_send_cmd(7U, s_card.rca << 16, MMC_RSP_R1B, resp, NULL, 0, false);
    if (rc != 0) {
        return -8;
    }

    /* CMD16: SET_BLOCKLEN 512 (required for SDSC, harmless for SDHC) */
    if (!s_card.high_capacity) {
        rc = mmc_send_cmd(16U, 512U, MMC_RSP_R1, resp, NULL, 0, false);
        if (rc != 0) {
            return -9;
        }
    }

    /* ACMD6: switch to 4-bit bus */
    rc = mmc_send_acmd(s_card.rca, 6U, 2U, MMC_RSP_R1, resp);
    if (rc == 0) {
        REG32(MMC_WIDTH) = 1U;
        s_card.bus_width = 4U;
    } else {
        REG32(MMC_WIDTH) = 0U;
        s_card.bus_width = 1U;
    }

    /* Raise clock to 24 MHz (clean OSC24M source; fast and rock-solid across cards) */
    if (mmc_set_clock(24000000UL) != 0) {
        return -10;
    }

    s_card.present = true;
    return 0;
}

int bsp_mmc_init(void)
{
    mmc_lock();
    int rc = bsp_mmc_init_locked();
    mmc_unlock();
    return rc;
}

bool bsp_mmc_is_present(void)
{
    return s_card.present;
}

const mmc_card_info_t *bsp_mmc_get_info(void)
{
    return s_card.present ? &s_card : NULL;
}

int bsp_mmc_read_blocks(uint32_t lba, uint32_t count, void *dst)
{
    uint8_t *out = (uint8_t *)dst;
    uint32_t resp[4];
    uint32_t bounce[128];

    if (!s_card.present || dst == NULL || count == 0U) {
        return -1;
    }

    mmc_lock();
    if (((uintptr_t)out & 3U) != 0U) {
        for (uint32_t i = 0; i < count; i++) {
            uint32_t addr = s_card.high_capacity ? (lba + i) : ((lba + i) * 512U);
            int rc = mmc_send_cmd(17U, addr, MMC_RSP_R1, resp, bounce, 1U, false);
            if (rc != 0) {
                mmc_unlock();
                return rc;
            }
            memcpy(out + i * 512U, bounce, 512U);
        }
        mmc_unlock();
        return 0;
    }

    while (count > 0U) {
        uint32_t chunk = (count > 128U) ? 128U : count;
        uint32_t addr = s_card.high_capacity ? lba : (lba * 512U);
        uint32_t cmd = (chunk == 1U) ? 17U : 18U;
        int rc = mmc_send_cmd(cmd, addr, MMC_RSP_R1, resp, out, chunk, false);
        if (rc != 0) {
            mmc_unlock();
            return rc;
        }
        lba += chunk;
        count -= chunk;
        out += chunk * 512U;
    }
    mmc_unlock();
    return 0;
}

int bsp_mmc_write_blocks(uint32_t lba, uint32_t count, const void *src)
{
    const uint8_t *in = (const uint8_t *)src;
    uint32_t resp[4];
    uint32_t bounce[128];

    if (!s_card.present || src == NULL || count == 0U) {
        return -1;
    }

    mmc_lock();
    if (((uintptr_t)in & 3U) != 0U) {
        for (uint32_t i = 0; i < count; i++) {
            uint32_t addr = s_card.high_capacity ? (lba + i) : ((lba + i) * 512U);
            memcpy(bounce, in + i * 512U, 512U);
            int rc = mmc_send_cmd(24U, addr, MMC_RSP_R1, resp, bounce, 1U, true);
            if (rc != 0) {
                mmc_unlock();
                return rc;
            }
        }
        mmc_unlock();
        return 0;
    }

    while (count > 0U) {
        uint32_t chunk = (count > 128U) ? 128U : count;
        uint32_t addr = s_card.high_capacity ? lba : (lba * 512U);
        uint32_t cmd = (chunk == 1U) ? 24U : 25U;
        int rc = mmc_send_cmd(cmd, addr, MMC_RSP_R1, resp, (void *)in, chunk, true);
        if (rc != 0) {
            mmc_unlock();
            return rc;
        }
        /* Wait until card finishes programming before returning */
        uint64_t deadline = bsp_timer_get_us64() + 2000000ULL;
        for (;;) {
            rc = mmc_send_cmd(13U, s_card.rca << 16, MMC_RSP_R1, resp, NULL, 0, false);
            if (rc == 0 && (resp[0] & BIT(8)) && ((resp[0] >> 9) & 0xFU) == 4U) {
                break; /* READY_FOR_DATA and TRAN state */
            }
            if (bsp_timer_get_us64() > deadline) {
                mmc_unlock();
                return -11;
            }
        }
        lba += chunk;
        count -= chunk;
        in += chunk * 512U;
    }
    mmc_unlock();
    return 0;
}
