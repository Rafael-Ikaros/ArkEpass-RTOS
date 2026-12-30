#pragma once

#include <stdint.h>

void bsp_ccu_init(void);
uint32_t bsp_ccu_set_cpu_mhz(uint32_t mhz);
uint32_t bsp_ccu_get_cpu_hz(void);
uint32_t bsp_ccu_get_dram_hz(void);
uint32_t bsp_ccu_get_periph_hz(void);
uint32_t bsp_ccu_get_ahb_hz(void);
uint32_t bsp_ccu_get_apb_hz(void);
void bsp_dram_qos_init(void);
void bsp_dram_qos_set_for_panel(uint32_t panel_w);
