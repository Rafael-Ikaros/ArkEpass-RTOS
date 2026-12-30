#include "bsp_ccu.h"
#include "suniv_regs.h"

#define CCU_PLL_CPU_CTRL    (SUNIV_CCU_BASE + 0x000)
#define CCU_PLL_DDR_CTRL    (SUNIV_CCU_BASE + 0x020)
#define CCU_PLL_PERIPH_CTRL (SUNIV_CCU_BASE + 0x028)
#define CCU_CPU_CLK_SRC     (SUNIV_CCU_BASE + 0x050)
#define CCU_AHB_APB_CFG     (SUNIV_CCU_BASE + 0x054)
#define CCU_BUS_CLK_GATING0 (SUNIV_CCU_BASE + 0x060)
#define CCU_BUS_CLK_GATING1 (SUNIV_CCU_BASE + 0x064)
#define CCU_BUS_CLK_GATING2 (SUNIV_CCU_BASE + 0x068)
#define CCU_BUS_SOFT_RST0   (SUNIV_CCU_BASE + 0x2C0)
#define CCU_BUS_SOFT_RST1   (SUNIV_CCU_BASE + 0x2C4)
#define CCU_BUS_SOFT_RST2   (SUNIV_CCU_BASE + 0x2D0)

static void ccu_spin(volatile uint32_t count)
{
    while (count--) {
        __asm volatile ("nop");
    }
}

uint32_t bsp_ccu_set_cpu_mhz(uint32_t mhz)
{
    uint32_t n;
    uint32_t val;

    if (mhz < 48) {
        mhz = 48;
    } else if (mhz > 720) {
        mhz = 720;
    }
    n = (mhz / 24U) - 1U;
    if (n > 31U) {
        n = 31U;
    }

    uint32_t prev = REG32(CCU_PLL_CPU_CTRL);

    /* Drain ARM926 write buffer before switching CPU clock mux */
    {
        uint32_t zero = 0U;
        __asm volatile ("mcr p15, 0, %0, c7, c10, 4" :: "r"(zero) : "memory");
    }

    /* Switch CPU clock source to OSC24M while changing PLL_CPU */
    val = REG32(CCU_CPU_CLK_SRC);
    val = (val & ~(0x3UL << 16)) | (0x1UL << 16);
    REG32(CCU_CPU_CLK_SRC) = val;
    ccu_spin(200);

    /* Configure PLL_CPU: K=0 (x1), M=0 (/1), P=0 (/1), N=n -> 24*(n+1) MHz */
    REG32(CCU_PLL_CPU_CTRL) = BIT(31) | (n << 8);
    for (uint32_t i = 0; i < 100000; i++) {
        if (REG32(CCU_PLL_CPU_CTRL) & BIT(28)) {
            break;
        }
    }
    ccu_spin(200);

    if (!(REG32(CCU_PLL_CPU_CTRL) & BIT(28))) {
        REG32(CCU_PLL_CPU_CTRL) = prev;
        for (uint32_t i = 0; i < 100000 && !(REG32(CCU_PLL_CPU_CTRL) & BIT(28)); i++) {
        }
        if (!(REG32(CCU_PLL_CPU_CTRL) & BIT(28))) {
            return SUNIV_OSC24M_HZ;
        }
        n = (prev >> 8) & 0x1FU;
    }

    /* Switch CPU clock source back to PLL_CPU */
    val = REG32(CCU_CPU_CLK_SRC);
    val = (val & ~(0x3UL << 16)) | (0x2UL << 16);
    REG32(CCU_CPU_CLK_SRC) = val;
    ccu_spin(200);

    return (n + 1U) * 24000000UL;
}

void bsp_ccu_init(void)
{
    /* Enable PIO clock gate */
    REG32(CCU_BUS_CLK_GATING2) |= BIT(19);

    /* Ensure PLL_PERIPH is enabled at 600 MHz (N=24, K=0 -> 24 * 25 = 600 MHz) if not locked */
    if (!(REG32(CCU_PLL_PERIPH_CTRL) & BIT(31))) {
        REG32(CCU_PLL_PERIPH_CTRL) = BIT(31) | (24UL << 8);
        for (uint32_t i = 0; i < 100000; i++) {
            if (REG32(CCU_PLL_PERIPH_CTRL) & BIT(28)) {
                break;
            }
        }
    }

    /* Set CPU to 600 MHz (24*25=600 MHz); paired with 156 MHz SiP DDR1 for zero bit-flip stability */
    bsp_ccu_set_cpu_mhz(600);

    /* Set AHB = PLL_PERIPH / 3 = 200 MHz, APB = AHB / 2 = 100 MHz */
    /* bits [13:12]=3 (pll-periph/prediv), [7:6]=2 (prediv=3), [5:4]=0 (div=1), [9:8]=1 (apb/2) */
    REG32(CCU_AHB_APB_CFG) = (0x3UL << 12) | (0x1UL << 8) | (0x2UL << 6);
    ccu_spin(200);
}

uint32_t bsp_ccu_get_cpu_hz(void)
{
    uint32_t src = (REG32(CCU_CPU_CLK_SRC) >> 16) & 0x3U;

    if (src == 0U) {
        return SUNIV_OSC32K_HZ;
    }
    if (src == 1U) {
        return SUNIV_OSC24M_HZ;
    }
    uint32_t reg = REG32(CCU_PLL_CPU_CTRL);
    uint32_t n = ((reg >> 8) & 0x1FU) + 1U;
    uint32_t k = ((reg >> 4) & 0x3U) + 1U;
    uint32_t m = (reg & 0x3U) + 1U;
    uint32_t p = 1U << ((reg >> 16) & 0x3U);
    return (SUNIV_OSC24M_HZ * n * k) / (m * p);
}

uint32_t bsp_ccu_get_dram_hz(void)
{
    uint32_t reg = REG32(CCU_PLL_DDR_CTRL);
    if (!(reg & BIT(31))) {
        return 0U;
    }
    uint32_t n = ((reg >> 8) & 0x1FU) + 1U;
    uint32_t k = ((reg >> 4) & 0x3U) + 1U;
    uint32_t m = (reg & 0x3U) + 1U;
    /* PLL_DDR runs at 2x DDR1 bus clock */
    return ((SUNIV_OSC24M_HZ * n * k) / m) / 2U;
}

uint32_t bsp_ccu_get_periph_hz(void)
{
    uint32_t reg = REG32(CCU_PLL_PERIPH_CTRL);
    uint32_t n = ((reg >> 8) & 0x1FU) + 1U;
    uint32_t k = ((reg >> 4) & 0x3U) + 1U;
    return SUNIV_OSC24M_HZ * n * k;
}

uint32_t bsp_ccu_get_ahb_hz(void)
{
    uint32_t reg = REG32(CCU_AHB_APB_CFG);
    uint32_t mux = (reg >> 12) & 0x3U;
    uint32_t div = 1U << ((reg >> 4) & 0x3U);
    uint32_t prediv = ((reg >> 6) & 0x3U) + 1U;
    uint32_t parent;

    if (mux == 0U) {
        parent = SUNIV_OSC32K_HZ;
    } else if (mux == 1U) {
        parent = SUNIV_OSC24M_HZ;
    } else if (mux == 2U) {
        parent = bsp_ccu_get_cpu_hz();
    } else {
        parent = bsp_ccu_get_periph_hz() / prediv;
    }
    return parent / div;
}

uint32_t bsp_ccu_get_apb_hz(void)
{
    uint32_t reg = REG32(CCU_AHB_APB_CFG);
    uint32_t apb_bits = (reg >> 8) & 0x3U;
    static const uint32_t apb_div_table[4] = { 2U, 2U, 4U, 8U };
    return bsp_ccu_get_ahb_hz() / apb_div_table[apb_bits];
}

void bsp_dram_qos_init(void)
{
    /* F1C200s DRAMC master port arbitration (0x01C01100+):
     *   [29:28] QoS (0..3), [15:12] ACS (0..15 burst grant), [27:16]/[11:0] BWL.
     * Keep DEBE & DEFE at highest QoS=3 / ACS=15 so real-time 76.3 MHz scanout
     * never starves, and keep VE (H.264 decode + SDROT) at QoS=0 / ACS=0 so
     * display FIFOs (including right-side UI strip) stay rock-steady without jitter. */
    REG32(SUNIV_DRAMC_BASE + 0x11C) = 0x3000F000UL; /* DEFE: QoS=3, ACS=15 */
    REG32(SUNIV_DRAMC_BASE + 0x118) = 0x3000F000UL; /* DEBE: QoS=3, ACS=15 */
    REG32(SUNIV_DRAMC_BASE + 0x120) = 0x00000000UL; /* VE:   QoS=0, ACS=0  */
}

void bsp_dram_qos_set_for_panel(uint32_t panel_w)
{
    REG32(SUNIV_DRAMC_BASE + 0x11C) = 0x3000F000UL; /* DEFE: QoS=3, ACS=15 */
    REG32(SUNIV_DRAMC_BASE + 0x118) = 0x3000F000UL; /* DEBE: QoS=3, ACS=15 */
    if (panel_w > 0U && panel_w < 720U) {
        /* 360x640 / 384x640 small panels run at 21-24 MHz PCLK with ample DRAM
         * headroom; raise VE priority to QoS=1, ACS=4 to cut 720p decode + SDROT latency. */
        REG32(SUNIV_DRAMC_BASE + 0x120) = 0x10004000UL;
    } else {
        /* Wide >=720p/800p panels (40-76.3 MHz): keep VE at QoS=0, ACS=0. */
        REG32(SUNIV_DRAMC_BASE + 0x120) = 0x00000000UL;
    }
}
