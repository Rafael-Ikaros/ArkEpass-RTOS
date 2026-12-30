/*
 * Allwinner F1C100s / F1C200s (suniv) DDR1 initialization for eGON.BT0 SPL
 * Configured at Allwinner official 156 MHz SiP DDR1 spec with relaxed timings,
 * high-temperature refresh margin, and eye-centered readpipe selection.
 */
#include <stdint.h>
#include "bsp_timer.h"
#include "suniv_regs.h"

#define PIO_SDRAM_DRV           (SUNIV_PIO_BASE + 0x2C0UL)
#define PIO_SDRAM_PULL          (SUNIV_PIO_BASE + 0x2C4UL)

#define CCU_PLL_DDR_CTRL        (SUNIV_CCU_BASE + 0x020UL)
#define CCU_PLL_DDR_PAT         (SUNIV_CCU_BASE + 0x290UL)
#define CCU_AHB_GATE0           (SUNIV_CCU_BASE + 0x060UL)
#define CCU_AHB_RST0            (SUNIV_CCU_BASE + 0x2C0UL)

#define DRAM_SCONR              (SUNIV_DRAMC_BASE + 0x00UL)
#define DRAM_STMG0R             (SUNIV_DRAMC_BASE + 0x04UL)
#define DRAM_STMG1R             (SUNIV_DRAMC_BASE + 0x08UL)
#define DRAM_SCTLR              (SUNIV_DRAMC_BASE + 0x0CUL)
#define DRAM_SREFR              (SUNIV_DRAMC_BASE + 0x10UL)
#define DRAM_DDLYR              (SUNIV_DRAMC_BASE + 0x24UL)
#define DRAM_DRPTR0             (SUNIV_DRAMC_BASE + 0x30UL)
#define DRAM_DRPTR1             (SUNIV_DRAMC_BASE + 0x34UL)
#define DRAM_DRPTR2             (SUNIV_DRAMC_BASE + 0x38UL)
#define DRAM_DRPTR3             (SUNIV_DRAMC_BASE + 0x3CUL)

#define SDRAM_BASE              0x80000000UL
#define DRAM_CLK_MHZ            156U

/* Conservative DDR1 timings at 156 MHz (6.41 ns/cycle) with wide thermal margin:
 *  tRAS = 9 cycles (57.7 ns >= 45 ns), tRCD = 3 (19.2 ns >= 18 ns),
 *  tRP  = 3 (19.2 ns >= 18 ns), tRFC = 14 (89.7 ns >= 75 ns), tRC = 12 (76.9 ns >= 65 ns). */
#define SDR_T_CAS               0x2U
#define SDR_T_RAS               0x9U
#define SDR_T_RCD               0x3U
#define SDR_T_RP                0x3U
#define SDR_T_WR                0x3U
#define SDR_T_RFC               0xEU
#define SDR_T_XSR               0xF9U
#define SDR_T_RC                0xCU
#define SDR_T_INIT              0x8U
#define SDR_T_INIT_REF          0x7U
#define SDR_T_WTR               0x2U
#define SDR_T_RRD               0x2U
#define SDR_T_XP                0x0U

static uint32_t s_dram_actual_clk_mhz = 0U;

typedef struct {
    uint32_t size;
    uint32_t clk;
    uint32_t access_mode;
    uint32_t cs_num;
    uint32_t ddr8_remap;
    uint32_t sdr_ddr; /* 0=SDR, 1=DDR */
    uint32_t bwidth;
    uint32_t col_width;
    uint32_t row_width;
    uint32_t bank_size;
    uint32_t cas;
} spl_dram_para_t;

static int dram_initial(void)
{
    uint32_t t = 0xFFFFFFU;
    REG32(DRAM_SCTLR) |= 0x1UL;
    while ((REG32(DRAM_SCTLR) & 0x1UL) && t--) {
        if (t == 0U) return 0;
    }
    return 1;
}

static int dram_delay_scan(void)
{
    uint32_t t = 0xFFFFFFU;
    REG32(DRAM_DDLYR) |= 0x1UL;
    while ((REG32(DRAM_DDLYR) & 0x1UL) && t--) {
        if (t == 0U) return 0;
    }
    return 1;
}

static void dram_set_autofresh_cycle(uint32_t clk)
{
    uint32_t val = 0;
    uint32_t row = (REG32(DRAM_SCONR) & 0x1E0UL) >> 5;
    /* Tighten auto-refresh from 7.8 us (499/64) to 6.0 us (384/64) for enclosed
     * warm-die SiP DDR1 retention margin (<0.4% extra bus overhead at 156 MHz). */
    if (row == 0xCU) {
        val = (clk * 384U) >> 6;
    } else if (row == 0xBU) {
        val = (clk * 384U) >> 5;
    }
    REG32(DRAM_SREFR) = val;
}

static int dram_para_setup(const spl_dram_para_t *p)
{
    uint32_t val =
        (p->ddr8_remap) |
        (0x1UL << 1) |
        ((p->bank_size >> 2) << 3) |
        ((p->cs_num >> 1) << 4) |
        ((p->row_width - 1U) << 5) |
        ((p->col_width - 1U) << 9) |
        ((p->sdr_ddr ? (p->bwidth >> 4) : (p->bwidth >> 5)) << 13) |
        (p->access_mode << 15) |
        (p->sdr_ddr << 16);

    REG32(DRAM_SCONR) = val;
    REG32(DRAM_SCTLR) |= (1UL << 19);
    return dram_initial();
}

static uint32_t dram_check_delay(uint32_t bwidth)
{
    uint32_t dsize = (bwidth == 16U) ? 4U : 2U;
    uint32_t num = 0;
    for (uint32_t i = 0; i < dsize; i++) {
        uint32_t dflag = 0;
        if (i == 0U) dflag = REG32(DRAM_DRPTR0);
        else if (i == 1U) dflag = REG32(DRAM_DRPTR1);
        else if (i == 2U) dflag = REG32(DRAM_DRPTR2);
        else dflag = REG32(DRAM_DRPTR3);
        for (uint32_t j = 0; j < 32U; j++) {
            if (dflag & 1U) num++;
            dflag >>= 1;
        }
    }
    return num;
}

static uint32_t dram_check_type(spl_dram_para_t *p)
{
    uint32_t times = 0;
    for (uint32_t i = 0; i < 8U; i++) {
        uint32_t v = REG32(DRAM_SCTLR);
        v = (v & ~(0x7UL << 6)) | (i << 6);
        REG32(DRAM_SCTLR) = v;
        dram_delay_scan();
        if (REG32(DRAM_DDLYR) & 0x30UL) {
            times++;
        }
    }
    if (times == 8U) {
        p->sdr_ddr = 0U;
        return 0U;
    }
    p->sdr_ddr = 1U;
    return 1U;
}

static void dram_scan_readpipe(const spl_dram_para_t *p)
{
    if (p->sdr_ddr == 1U) {
        uint32_t scores[8];
        uint32_t max_val = 0U;
        for (uint32_t i = 0; i < 8U; i++) {
            uint32_t v = REG32(DRAM_SCTLR);
            REG32(DRAM_SCTLR) = (v & ~(0x7UL << 6)) | (i << 6);
            dram_delay_scan();
            uint32_t cur = 0U;
            if (((REG32(DRAM_DDLYR) >> 4) & 0x3UL) == 0U) {
                cur = dram_check_delay(p->bwidth);
            }
            scores[i] = cur;
            if (cur > max_val) {
                max_val = cur;
            }
        }
        /* Pick the center of the widest contiguous passing plateau instead of
         * the left edge, maximizing setup/hold margin across temperature drift. */
        uint32_t rp_best = 0U;
        if (max_val > 0U) {
            uint32_t best_len = 0U;
            uint32_t best_mid = 0U;
            uint32_t i = 0U;
            while (i < 8U) {
                if (scores[i] == max_val) {
                    uint32_t lo = i;
                    while (i + 1U < 8U && scores[i + 1U] == max_val) {
                        i++;
                    }
                    uint32_t len = i - lo + 1U;
                    if (len > best_len) {
                        best_len = len;
                        best_mid = (lo + i) / 2U;
                    }
                }
                i++;
            }
            rp_best = best_mid;
        }
        uint32_t v = REG32(DRAM_SCTLR);
        REG32(DRAM_SCTLR) = (v & ~(0x7UL << 6)) | (rp_best << 6);
        dram_delay_scan();
    }
}

static void dram_detect_size(spl_dram_para_t *p)
{
    uint32_t colflag = 10U, rowflag = 13U;
    uint32_t count = 0;

    p->col_width = colflag;
    p->row_width = rowflag;
    dram_para_setup(p);
    dram_scan_readpipe(p);

    for (uint32_t i = 0; i < 32U; i++) {
        *(volatile uint8_t *)(SDRAM_BASE + 0x200UL + i) = 0x11U;
        *(volatile uint8_t *)(SDRAM_BASE + 0x600UL + i) = 0x22U;
    }
    for (uint32_t i = 0; i < 32U; i++) {
        if (*(volatile uint8_t *)(SDRAM_BASE + 0x200UL + i) == 0x22U) {
            count++;
        }
    }
    colflag = (count == 32U) ? 9U : 10U;

    p->col_width = colflag;
    p->row_width = rowflag;
    dram_para_setup(p);

    uint32_t addr1 = (colflag == 10U) ? (SDRAM_BASE + 0x400000UL) : (SDRAM_BASE + 0x200000UL);
    uint32_t addr2 = (colflag == 10U) ? (SDRAM_BASE + 0xC00000UL) : (SDRAM_BASE + 0x600000UL);
    count = 0;
    for (uint32_t i = 0; i < 32U; i++) {
        *(volatile uint8_t *)(addr1 + i) = 0x33U;
        *(volatile uint8_t *)(addr2 + i) = 0x44U;
    }
    for (uint32_t i = 0; i < 32U; i++) {
        if (*(volatile uint8_t *)(addr1 + i) == 0x44U) {
            count++;
        }
    }
    rowflag = (count == 32U) ? 12U : 13U;

    p->col_width = colflag;
    p->row_width = rowflag;
    if (p->row_width != 13U) {
        p->size = 16U;
    } else if (p->col_width == 10U) {
        p->size = 64U;
    } else {
        p->size = 32U;
    }

    dram_set_autofresh_cycle(p->clk);
    p->access_mode = 0U;
    dram_para_setup(p);
}

static uint32_t dram_init_at_clk(uint32_t clk_mhz)
{
    spl_dram_para_t para = {
        .size        = 32U,
        .clk         = clk_mhz,
        .access_mode = 1U,
        .cs_num      = 1U,
        .ddr8_remap  = 0U,
        .sdr_ddr     = 1U,
        .bwidth      = 16U,
        .col_width   = 10U,
        .row_width   = 13U,
        .bank_size   = 4U,
        .cas         = 0x3U,
    };

    /* Set PB3 to IO disable (func 7) as in U-Boot dram_suniv.c */
    uint32_t pb_cfg0 = SUNIV_PIO_BASE + 1U * 0x24U;
    uint32_t v = REG32(pb_cfg0);
    REG32(pb_cfg0) = (v & ~(0xFUL << 12)) | (0x7UL << 12);
    bsp_udelay(5000);

    REG32(PIO_SDRAM_DRV) = (para.clk >= 180U) ? 0xFFFUL : 0xAAAUL;

    /* Program PLL_DDR (PLL5) = 24 MHz * N * K / M = 2 * para.clk */
    uint32_t m = (para.clk <= 96U) ? 2U : 1U;
    uint32_t n = (para.clk * 2U) / (24U / m);
    uint32_t pll = BIT(31) | BIT(20) | ((n - 1U) << 8) | (0U << 4) | (m - 1U);
    REG32(CCU_PLL_DDR_CTRL) = pll;
    REG32(CCU_PLL_DDR_CTRL) |= BIT(20);
    while (!(REG32(CCU_PLL_DDR_CTRL) & BIT(28))) {
    }
    bsp_udelay(5000);

    /* Un-gate & pulse reset for DRAMC (bit 14 in AHB0) */
    REG32(CCU_AHB_GATE0) |= BIT(14);
    REG32(CCU_AHB_RST0) &= ~BIT(14);
    bsp_udelay(50);
    REG32(CCU_AHB_RST0) |= BIT(14);

    v = REG32(PIO_SDRAM_PULL);
    REG32(PIO_SDRAM_PULL) = (v & ~BIT(16)) | ((para.sdr_ddr == 1U ? 1UL : 0UL) << 16);

    REG32(DRAM_STMG0R) = (SDR_T_CAS << 0) | (SDR_T_RAS << 3) | (SDR_T_RCD << 7) |
                         (SDR_T_RP << 10) | (SDR_T_WR << 13) | (SDR_T_RFC << 15) |
                         (SDR_T_XSR << 19) | (SDR_T_RC << 28);
    REG32(DRAM_STMG1R) = (SDR_T_INIT << 0) | (SDR_T_INIT_REF << 16) |
                         (SDR_T_WTR << 20) | (SDR_T_RRD << 22) | (SDR_T_XP << 25);

    dram_para_setup(&para);
    dram_check_type(&para);

    v = REG32(PIO_SDRAM_PULL);
    REG32(PIO_SDRAM_PULL) = (v & ~BIT(16)) | ((para.sdr_ddr == 1U ? 1UL : 0UL) << 16);

    dram_set_autofresh_cycle(para.clk);
    dram_scan_readpipe(&para);
    dram_detect_size(&para);

    if (para.size < 32U) {
        return 0U;
    }

    /* Multi-region DRAM stability test across the detected physical span */
    static const uint32_t offs[4] = { 0x00000000UL, 0x00800000UL, 0x01800000UL, 0x01F00000UL };
    for (uint32_t r = 0; r < 4U; r++) {
        volatile uint32_t *dram = (volatile uint32_t *)(SDRAM_BASE + offs[r]);
        uint32_t seed = 0xA55A5AA5UL ^ (r << 12);
        for (uint32_t i = 0; i < 128U; i++) {
            dram[i] = (i & 1U) ? ~(seed ^ (i * 0x01010101UL)) : (seed ^ (i * 0x01010101UL));
        }
        for (uint32_t i = 0; i < 128U; i++) {
            uint32_t exp = (i & 1U) ? ~(seed ^ (i * 0x01010101UL)) : (seed ^ (i * 0x01010101UL));
            if (dram[i] != exp) {
                return 0U;
            }
        }
    }
    s_dram_actual_clk_mhz = clk_mhz;
    return para.size;
}

uint32_t spl_dram_get_clk_mhz(void)
{
    return s_dram_actual_clk_mhz;
}

uint32_t spl_dram_init(void)
{
    /* Run at official Allwinner F1C100s/F1C200s SiP DDR1 spec (156 MHz) for
     * zero bit-flip long-run thermal stability; fall back to 144 MHz if needed. */
    uint32_t sz = dram_init_at_clk(DRAM_CLK_MHZ);
    if (sz >= 32U) {
        return sz;
    }
    return dram_init_at_clk(144U);
}
