#include <stddef.h>
#include "bsp_timer.h"
#include "suniv_regs.h"

#define TMR_IRQ_EN_REG      (SUNIV_TIMER_BASE + 0x00)
#define TMR_IRQ_ST_REG      (SUNIV_TIMER_BASE + 0x04)
#define TMR_CTL_REG(n)      (SUNIV_TIMER_BASE + 0x10 + 0x10U * (n))
#define TMR_INTVAL_REG(n)   (SUNIV_TIMER_BASE + 0x14 + 0x10U * (n))
#define TMR_CNTVAL_REG(n)   (SUNIV_TIMER_BASE + 0x18 + 0x10U * (n))

#define TMR_CTL_ENABLE          BIT(0)
#define TMR_CTL_RELOAD          BIT(1)
#define TMR_CTL_SRC_OSC24M      (1UL << 2)
#define TMR_CTL_ONESHOT         BIT(7)

static volatile uint32_t s_tmr1_last = 0xFFFFFFFFUL;
static volatile uint64_t s_tmr1_accum_ticks = 0;

static void timer1_sync(void)
{
    uint32_t old = REG32(TMR_CNTVAL_REG(1));
    while ((old - REG32(TMR_CNTVAL_REG(1))) < 3U) {
        __asm volatile ("nop");
    }
}

void bsp_timer_init_highres(void)
{
    /* Timer 1: continuous 24 MHz down-counter for microsecond timestamps */
    REG32(TMR_IRQ_EN_REG) &= ~BIT(1);
    REG32(TMR_CTL_REG(1)) = 0;
    REG32(TMR_INTVAL_REG(1)) = 0xFFFFFFFFUL;
    REG32(TMR_CTL_REG(1)) = TMR_CTL_ENABLE | TMR_CTL_RELOAD | TMR_CTL_SRC_OSC24M;
    s_tmr1_last = 0xFFFFFFFFUL;
    s_tmr1_accum_ticks = 0;
}

void bsp_timer_init_tick(uint32_t tick_hz, suniv_irq_handler_t tick_isr)
{
    uint32_t interval = SUNIV_OSC24M_HZ / tick_hz;

    REG32(TMR_IRQ_EN_REG) &= ~BIT(0);
    REG32(TMR_CTL_REG(0)) &= ~TMR_CTL_ENABLE;
    timer1_sync();

    REG32(TMR_INTVAL_REG(0)) = interval;
    REG32(TMR_IRQ_ST_REG) = BIT(0);
    REG32(TMR_CTL_REG(0)) = TMR_CTL_SRC_OSC24M;

    bsp_intc_register(SUNIV_IRQ_TIMER0, tick_isr, NULL);
    bsp_intc_enable(SUNIV_IRQ_TIMER0);

    REG32(TMR_IRQ_EN_REG) |= BIT(0);
    REG32(TMR_CTL_REG(0)) = TMR_CTL_ENABLE | TMR_CTL_RELOAD | TMR_CTL_SRC_OSC24M;
}

void bsp_timer0_clear_irq(void)
{
    REG32(TMR_IRQ_ST_REG) = BIT(0);
}

uint64_t bsp_timer_get_us64(void)
{
    uint32_t cpsr = suniv_irq_save();
    uint32_t now;
    uint32_t delta;
    uint64_t ticks;

    now = REG32(TMR_CNTVAL_REG(1));
    delta = s_tmr1_last - now; /* unsigned wrap handles 0 -> 0xFFFFFFFF reload */
    s_tmr1_last = now;
    s_tmr1_accum_ticks += (uint64_t)delta;
    ticks = s_tmr1_accum_ticks;

    suniv_irq_restore(cpsr);
    return ticks / 24ULL;
}

uint32_t bsp_timer_get_us32(void)
{
    return (uint32_t)bsp_timer_get_us64();
}

void bsp_udelay(uint32_t us)
{
    uint32_t target = us * 24U;
    uint32_t prev = REG32(TMR_CNTVAL_REG(1));
    uint32_t elapsed = 0;

    while (elapsed < target) {
        uint32_t cur = REG32(TMR_CNTVAL_REG(1));
        elapsed += (prev - cur);
        prev = cur;
    }
}

void bsp_mdelay(uint32_t ms)
{
    while (ms--) {
        bsp_udelay(1000U);
    }
}
