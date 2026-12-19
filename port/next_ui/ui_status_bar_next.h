#pragma once

#include <stdint.h>
#include "lvgl.h"

void ui_status_bar_next_init(void);
void ui_status_bar_next_destroy(void);
void ui_status_bar_next_set_visible(bool visible);
void ui_status_bar_next_refresh(void);
void ui_battery_notify_key_activity(void);
void ui_battery_set_hwc_manual(bool manual_on);
