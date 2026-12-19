#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"

lv_obj_t *screen_shell_create(void);
void screen_shell_tick(void);
bool screen_shell_key(uint32_t key);
void screen_shell_set_return(int screen_id);
