#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"

#define EPASS_LV_KEY_PWR_SHORT  0xF000U
#define EPASS_LV_KEY_PWR_LONG   0xF001U

void key_rtos_init(void);
void key_rtos_destroy(void);
lv_indev_t *key_rtos_get_indev(void);
void key_rtos_mute(bool muted);
void key_rtos_inject(uint32_t lv_key);
void key_rtos_notify_remote_activity(void);
void key_rtos_clear_pending(void);
bool key_rtos_has_pending(void);
