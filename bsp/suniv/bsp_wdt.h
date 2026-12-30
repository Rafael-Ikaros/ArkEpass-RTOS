#pragma once

#include <stdint.h>

void bsp_wdt_enable(uint32_t timeout_sec);
void bsp_wdt_kick(void);
void bsp_wdt_disable(void);
void bsp_wdt_suspend(void);
void bsp_wdt_resume(void);
void bsp_wdt_reboot_now(void) __attribute__((noreturn));
void bsp_poweroff_assert_pe2(void);
