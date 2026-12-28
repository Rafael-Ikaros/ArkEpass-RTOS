/* Simulator LVGL config: inherits port/lv_conf.h 100%, switching LV_USE_OS to LV_OS_PTHREAD */
#ifndef LV_CONF_SIM_H
#define LV_CONF_SIM_H

#include "../port/lv_conf.h"

#undef LV_USE_OS
#define LV_USE_OS LV_OS_PTHREAD

#endif /* LV_CONF_SIM_H */
