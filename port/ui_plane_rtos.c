#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"
#include "bsp_disp.h"
#include "config.h"
#include "ui_plane_rtos.h"
#include "ui_screens/ui_plane.h"

static int s_layer = DRM_WARPPER_LAYER_UI;
static int s_x_off = (int)DISP_SAFE_OFFSET_X;
static bool s_bound = false;
static lv_anim_t s_plane_anim;
static bool s_anim_active = false;
static int32_t s_cur_y = DISP_PANEL_HEIGHT;

void ui_plane_device_bind(void *layer_animation)
{
    (void)layer_animation;
    s_bound = true;
}

void ui_plane_rtos_bind(int debe_layer, int x_offset)
{
    uint32_t sw = DISP_SAFE_WIDTH, sh = DISP_SAFE_HEIGHT;
    bsp_disp_get_safe_size(&sw, &sh);
    s_layer = debe_layer;
    s_x_off = x_offset;
    s_bound = true;
    s_cur_y = (int32_t)sh;
    bsp_disp_layer_set_pos(s_layer, s_x_off, s_cur_y);
    bsp_disp_commit();
}

static void plane_anim_exec_cb(void *var, int32_t v)
{
    (void)var;
    s_cur_y = v;
    bsp_disp_layer_set_pos(s_layer, s_x_off, s_cur_y);
    bsp_disp_commit();
}

void ui_plane_rtos_cancel_anim(int32_t y_pos)
{
    if (!s_bound) {
        return;
    }
    if (s_anim_active) {
        lv_anim_delete(&s_layer, plane_anim_exec_cb);
        s_anim_active = false;
    }
    s_cur_y = y_pos;
    bsp_disp_layer_set_pos(s_layer, s_x_off, s_cur_y);
    bsp_disp_commit();
}

static void plane_anim_completed_cb(lv_anim_t *a)
{
    (void)a;
    s_anim_active = false;
}

void ui_plane_move(int from_y, int to_y, int duration_us, int delay_us)
{
    if (!s_bound) {
        return;
    }

    if (s_anim_active) {
        lv_anim_delete(&s_layer, plane_anim_exec_cb);
        s_anim_active = false;
    }

    if (from_y == to_y) {
        s_cur_y = to_y;
        bsp_disp_layer_set_pos(s_layer, s_x_off, s_cur_y);
        bsp_disp_commit();
        return;
    }

    uint32_t dur_ms = (duration_us > 0) ? (uint32_t)(duration_us / 1000) : 0U;
    uint32_t del_ms = (delay_us > 0) ? (uint32_t)(delay_us / 1000) : 0U;

    if (dur_ms == 0U && del_ms == 0U) {
        plane_anim_exec_cb(&s_layer, to_y);
        return;
    }

    lv_anim_init(&s_plane_anim);
    lv_anim_set_var(&s_plane_anim, &s_layer);
    lv_anim_set_exec_cb(&s_plane_anim, plane_anim_exec_cb);
    lv_anim_set_values(&s_plane_anim, from_y, to_y);
    lv_anim_set_duration(&s_plane_anim, dur_ms);
    lv_anim_set_delay(&s_plane_anim, del_ms);
    lv_anim_set_path_cb(&s_plane_anim, lv_anim_path_ease_in_out);
    lv_anim_set_completed_cb(&s_plane_anim, plane_anim_completed_cb);
    s_anim_active = true;
    lv_anim_start(&s_plane_anim);
}
