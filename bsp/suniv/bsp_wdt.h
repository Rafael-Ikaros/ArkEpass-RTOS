#pragma once

#include <stdbool.h>
#include <stdint.h>

void bsp_wdt_enable(uint32_t timeout_sec);
void bsp_wdt_kick(void);
void bsp_wdt_disable(void);
void bsp_wdt_suspend(void);
void bsp_wdt_resume(void);
bool bsp_wdt_is_suspended(void);
void bsp_wdt_get_regs(uint32_t *cfg_out, uint32_t *mode_out);
void bsp_wdt_reboot_now(void) __attribute__((noreturn));
void bsp_poweroff_assert_pe2(void);
