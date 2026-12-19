#include <stddef.h>
#include "bsp_intc.h"
#include "suniv_regs.h"

#define INTC_VECTOR_REG         (SUNIV_INTC_BASE + 0x00)
#define INTC_BASE_ADDR_REG      (SUNIV_INTC_BASE + 0x04)
#define INTC_NMI_CTRL_REG       (SUNIV_INTC_BASE + 0x0C)
#define INTC_PENDING_REG(n)     (SUNIV_INTC_BASE + 0x10 + 4U * (n))
#define INTC_ENABLE_REG(n)      (SUNIV_INTC_BASE + 0x20 + 4U * (n))
#define INTC_MASK_REG(n)        (SUNIV_INTC_BASE + 0x30 + 4U * (n))

typedef struct {
    suniv_irq_handler_t handler;
    void *arg;
} irq_slot_t;

static irq_slot_t s_irq_table[SUNIV_IRQ_MAX];

void bsp_intc_init(void)
{
    uint32_t i;

    REG32(INTC_BASE_ADDR_REG) = 0;
    for (i = 0; i < 2; i++) {
        REG32(INTC_ENABLE_REG(i)) = 0;
        REG32(INTC_MASK_REG(i)) = 0;
        REG32(INTC_PENDING_REG(i)) = 0xFFFFFFFFUL;
    }
    for (i = 0; i < SUNIV_IRQ_MAX; i++) {
        s_irq_table[i].handler = NULL;
        s_irq_table[i].arg = NULL;
    }
}

void bsp_intc_register(uint32_t irq, suniv_irq_handler_t handler, void *arg)
{
    if (irq >= SUNIV_IRQ_MAX) {
        return;
    }
    s_irq_table[irq].handler = handler;
    s_irq_table[irq].arg = arg;
}

void bsp_intc_enable(uint32_t irq)
{
    if (irq >= SUNIV_IRQ_MAX) {
        return;
    }
    uint32_t reg = irq / 32U;
    uint32_t bit = irq % 32U;
    REG32(INTC_MASK_REG(reg)) &= ~BIT(bit);
    REG32(INTC_ENABLE_REG(reg)) |= BIT(bit);
}

void bsp_intc_disable(uint32_t irq)
{
    if (irq >= SUNIV_IRQ_MAX) {
        return;
    }
    uint32_t reg = irq / 32U;
    uint32_t bit = irq % 32U;
    REG32(INTC_ENABLE_REG(reg)) &= ~BIT(bit);
}

void bsp_intc_dispatch(void)
{
    uint32_t hwirq = REG32(INTC_VECTOR_REG) >> 2;

    if (hwirq == 0 && !(REG32(INTC_PENDING_REG(0)) & BIT(0))) {
        return;
    }

    do {
        if (hwirq < SUNIV_IRQ_MAX && s_irq_table[hwirq].handler != NULL) {
            s_irq_table[hwirq].handler(hwirq, s_irq_table[hwirq].arg);
        }
        if (hwirq == 0) {
            REG32(INTC_PENDING_REG(0)) = BIT(0);
        }
        hwirq = REG32(INTC_VECTOR_REG) >> 2;
    } while (hwirq != 0);
}
