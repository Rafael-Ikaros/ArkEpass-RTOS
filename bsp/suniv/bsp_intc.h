#pragma once

#include <stdint.h>

typedef void (*suniv_irq_handler_t)(uint32_t irq, void *arg);

void bsp_intc_init(void);
void bsp_intc_register(uint32_t irq, suniv_irq_handler_t handler, void *arg);
void bsp_intc_enable(uint32_t irq);
void bsp_intc_disable(uint32_t irq);
void bsp_intc_dispatch(void);
