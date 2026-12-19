#pragma once

#include <stdint.h>

void bsp_pwm0_init(void);
void bsp_pwm0_set_backlight(uint8_t duty_0_to_255);
uint8_t bsp_pwm0_get_backlight(void);
/* Map UI brightness level 1..9 (epass.dtsi brightness-levels curve) */
void bsp_pwm0_set_brightness_level(int level_1_to_9);
