#pragma once

#include <stdint.h>
#include <lvgl/lvgl.h>

#ifdef __cplusplus
extern "C" {
#endif

lv_obj_t *screen_lockhint_create(void);
void screen_lockhint_show_prompt(void);
void screen_lockhint_show_progress(uint32_t held_ms, uint32_t target_ms);
void screen_lockhint_show_interrupted(void);
void screen_lockhint_show_locked(void);

#ifdef __cplusplus
}
#endif
