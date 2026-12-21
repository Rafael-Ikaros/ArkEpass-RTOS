#pragma once
/*
 * Runtime resolution-adaptive override of drm_app_neo/src/ui_metrics.h
 * (keeps third_party/drm_app_neo submodule 100% untouched):
 *   - 360x640 Pass (v0.2-v0.6) -> ui_host_get_scale() == 1
 *   - 800x1280 ArkEPass B0.1   -> ui_host_get_scale() == 2
 */
#include "config.h"

#ifndef UI_SCALE
#define UI_SCALE 1
#endif

#if defined(EPASS_RUNTIME_UI_SCALE) && !defined(EPASS_HOST_TEST)
extern int ui_host_get_scale(void);
#define S(x) ((x) * ui_host_get_scale())
#include "ui/font_registry.h"
#define font_get(role, base_px) font_get((role), S(base_px))
#define lv_image_set_scale(obj, zoom) lv_image_set_scale((obj), (uint32_t)S(zoom))
#else
#define S(x) ((x) * UI_SCALE)
#endif

#define UI_BASE_WIDTH  360
#define UI_BASE_HEIGHT 640

enum {
    UI_MENU_X = 152,
    UI_MENU_WIDTH = 196,
    UI_MENU_ROW_HEIGHT = 48,
    UI_MENU_ROW_STEP = 50,
    UI_TOUCH_TOP = 112,
    UI_TOUCH_HEIGHT = 240,
};

#define UI_SAFE_MARGIN 8

enum {
    UI_FONT_TITLE = 24,
    UI_FONT_HEAD = 20,
    UI_FONT_BODY = 16,
    UI_FONT_UI = 15,
    UI_FONT_META = 13,
};
