#include "bsp_wdt.h"
#include "suniv_regs.h"

#define WDT_CTRL_REG        (SUNIV_WDT_BASE + 0x10)
#define WDT_CFG_REG         (SUNIV_WDT_BASE + 0x14)
#define WDT_MODE_REG        (SUNIV_WDT_BASE + 0x18)

#define WDT_CTRL_RELOAD     ((0x0A57UL << 1) | BIT(0))
#define WDT_CFG_SYS_RESET   0x01UL
#define WDT_MODE_EN         BIT(0)

static uint32_t wdt_sec_to_sel(uint32_t sec)
{
    if (sec <= 1U)  return 0x1U;
    if (sec <= 2U)  return 0x2U;
    if (sec <= 3U)  return 0x3U;
    if (sec <= 4U)  return 0x4U;
    if (sec <= 5U)  return 0x5U;
    if (sec <= 6U)  return 0x6U;
    if (sec <= 8U)  return 0x7U;
    if (sec <= 10U) return 0x8U;
    if (sec <= 12U) return 0x9U;
    if (sec <= 14U) return 0xAU;
    return 0xBU; /* 16s */
}

static volatile uint32_t s_wdt_timeout_sec = 0U;
static volatile uint32_t s_wdt_suspend_depth = 0U;

void bsp_wdt_enable(uint32_t timeout_sec)
{
    uint32_t cpsr = suniv_irq_save();
    s_wdt_timeout_sec = timeout_sec ? timeout_sec : 16U;
    if (s_wdt_suspend_depth == 0U) {
        uint32_t sel = wdt_sec_to_sel(s_wdt_timeout_sec);
        REG32(WDT_CFG_REG) = WDT_CFG_SYS_RESET;
        REG32(WDT_MODE_REG) = (sel << 4) | WDT_MODE_EN;
        (void)REG32(WDT_MODE_REG); /* Sync APB write before reload */
        REG32(WDT_CTRL_REG) = WDT_CTRL_RELOAD;
    }
    suniv_irq_restore(cpsr);
}

void bsp_wdt_kick(void)
{
    REG32(WDT_CTRL_REG) = WDT_CTRL_RELOAD;
}

void bsp_wdt_disable(void)
{
    uint32_t cpsr = suniv_irq_save();
    s_wdt_timeout_sec = 0U;
    REG32(WDT_MODE_REG) = 0U;
    suniv_irq_restore(cpsr);
}

void bsp_wdt_suspend(void)
{
    uint32_t cpsr = suniv_irq_save();
    s_wdt_suspend_depth++;
    REG32(WDT_MODE_REG) = 0U;
    suniv_irq_restore(cpsr);
}

void bsp_wdt_resume(void)
{
    uint32_t cpsr = suniv_irq_save();
    if (s_wdt_suspend_depth > 0U) {
        s_wdt_suspend_depth--;
    }
    if (s_wdt_suspend_depth == 0U && s_wdt_timeout_sec > 0U) {
        uint32_t sel = wdt_sec_to_sel(s_wdt_timeout_sec);
        REG32(WDT_CFG_REG) = WDT_CFG_SYS_RESET;
        REG32(WDT_MODE_REG) = (sel << 4) | WDT_MODE_EN;
        (void)REG32(WDT_MODE_REG);
        REG32(WDT_CTRL_REG) = WDT_CTRL_RELOAD;
    }
    suniv_irq_restore(cpsr);
}

bool bsp_wdt_is_suspended(void)
{
    return s_wdt_suspend_depth > 0U;
}

void bsp_wdt_get_regs(uint32_t *cfg_out, uint32_t *mode_out)
{
    if (cfg_out)  *cfg_out  = REG32(WDT_CFG_REG);
    if (mode_out) *mode_out = REG32(WDT_MODE_REG);
}

void bsp_wdt_reboot_now(void)
{
    /*
     * Drive PE2 LOW before watchdog reset:
     * - On ArkEPass B0.1, PE2 is XR819_RESET_N (active-low): holds XR819 in
     *   clean hardware reset throughout the 0.5s WDT countdown.
     * - On ArkEPass v0.5/v0.6, PE2 is gpio-poweroff (active-high): clearing
     *   DAT before setting Output keeps it safely inactive with no high glitch.
     * Also release PF0..PF5 to Hi-Z input to avoid back-powering XR819 SDIO pins.
     */
    uint32_t pe_cfg0 = SUNIV_PIO_BASE + 0x90UL;
    uint32_t pe_dat  = SUNIV_PIO_BASE + 0xA0UL;
    uint32_t pf_cfg0 = SUNIV_PIO_BASE + 0xB4UL;
    uint32_t pf_pul0 = SUNIV_PIO_BASE + 0xD0UL;
    REG32(pf_cfg0) &= ~0x00FFFFFFUL;
    REG32(pf_pul0) &= ~0x00000FFFUL;
    REG32(pe_dat)  &= ~BIT(2);
    uint32_t v = REG32(pe_cfg0);
    v &= ~(0x7UL << 8);
    v |= (0x1UL << 8); /* PE2 = Output */
    REG32(pe_cfg0) = v;

    /* Mask all IRQ/FIQ so SysTick/FreeRTOS tasks cannot wake CPU or kick WDT */
    (void)suniv_irq_save();

    /* Reset WDT cleanly to 0.5s shortest interval and reload counter immediately */
    REG32(WDT_MODE_REG) = 0U;
    (void)REG32(WDT_MODE_REG);
    REG32(WDT_CFG_REG) = WDT_CFG_SYS_RESET;
    REG32(WDT_MODE_REG) = (0x0UL << 4) | WDT_MODE_EN; /* 0.5s shortest interval */
    (void)REG32(WDT_MODE_REG);
    REG32(WDT_CTRL_REG) = WDT_CTRL_RELOAD;
    for (;;) {
        suniv_wfi();
    }
}

void bsp_poweroff_assert_pe2(void)
{
    /* ArkEPass v0.5 / v0.6 DTS gpio-poweroff: PE2 (Port E pin 2), GPIO_ACTIVE_HIGH */
    uint32_t pe_cfg0 = SUNIV_PIO_BASE + 0x90UL;
    uint32_t pe_dat  = SUNIV_PIO_BASE + 0xA0UL;
    uint32_t v = REG32(pe_cfg0);
    v &= ~(0x7UL << 8);
    v |= (0x1UL << 8); /* PE2 = Output */
    REG32(pe_cfg0) = v;
    REG32(pe_dat) |= BIT(2);
}
