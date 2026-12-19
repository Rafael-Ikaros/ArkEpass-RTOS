#pragma once

#include <stdint.h>
#include "bsp_intc.h"

void bsp_timer_init_highres(void);
void bsp_timer_init_tick(uint32_t tick_hz, suniv_irq_handler_t tick_isr);
void bsp_timer0_clear_irq(void);

uint64_t bsp_timer_get_us64(void);
uint32_t bsp_timer_get_us32(void);
void bsp_udelay(uint32_t us);
void bsp_mdelay(uint32_t ms);
