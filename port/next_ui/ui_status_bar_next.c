/*
 * ArkEPass Next Top-Left Status Bar (Battery Icon + Charging Bolt + Soft Clock HH:MM)
 * on lv_layer_top(), plus DEBE 64x64 HWC Battery Overlay during pure video playback.
 */

#include "ui_status_bar_next.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "bsp_disp.h"
#include "bsp_lradc.h"
#include "bsp_timer.h"
#include "config.h"
#include "epass_apps/epass_apps_rtos.h"
#include "icons.h"
#include "soft_clock.h"
#ifndef UI_BATTERY_EMPTY_PERCENT
#define UI_BATTERY_EMPTY_PERCENT 5
#define UI_BATTERY_1_4_PERCENT   25
#define UI_BATTERY_1_2_PERCENT   50
#define UI_BATTERY_3_4_PERCENT   75
#endif
#include "ui/battery_level.h"
#include "ui/font_registry.h"
#include "ui/ui_theme.h"
#include "ui_metrics.h"
#include "ui_screens/handoff.h"
#include "ui_screens/screen_manager.h"
#include "ui_screens/ui_services.h"
#include "utils/settings.h"

extern settings_t g_settings;

static lv_timer_t        *s_timer = NULL;
static lv_obj_t          *s_bar_pill = NULL;
static lv_obj_t          *s_bat_lbl = NULL;
static lv_obj_t          *s_clk_lbl = NULL;
static bsp_battery_info_t s_last_bat;
static int                s_bars = 4;
static int                s_low_bat_count = 0;
static uint64_t           s_hwc_key_reveal_until_us = 0;
static bool               s_hwc_manual_override = false;
static bool               s_hwc_blink_phase = false;
static bool               s_bar_visible = true;

void ui_battery_notify_key_activity(void)
{
    s_hwc_key_reveal_until_us = bsp_timer_get_us64() + 3000000ULL;
}

void ui_battery_set_hwc_manual(bool manual_on)
{
    s_hwc_manual_override = manual_on;
}

static int status_bar_pad_x(void)
{
    uint32_t sw = DISP_SAFE_WIDTH, sh = DISP_SAFE_HEIGHT;
    bsp_disp_get_safe_size(&sw, &sh);
    int cw = S(UI_BASE_WIDTH);
    return ((int)sw > cw) ? (((int)sw - cw) / 2) : 0;
}

static void layout_status_bar(void)
{
    if (!s_bar_pill || !s_bat_lbl || !s_clk_lbl) {
        return;
    }
    lv_obj_set_pos(s_bar_pill, status_bar_pad_x() + S(8), S(8));
    lv_obj_set_hidden(s_bat_lbl, lv_label_get_text(s_bat_lbl)[0] == '\0');
}

void ui_status_bar_next_set_visible(bool visible)
{
    s_bar_visible = visible;
    if (s_bar_pill) {
        lv_obj_set_hidden(s_bar_pill, !visible);
    }
}

static void status_bar_timer_cb(lv_timer_t *t)
{
    (void)t;
    bsp_battery_read(&s_last_bat);

    bool app_running = epass_apps_is_running();
    screen_id_t cur = screens_current();

    /* 1. Update LVGL lv_layer_top() status bar (visible on all Next menu screens) */
    bool show_bar = s_bar_visible && !app_running && (cur != SCREEN_SPINNER) && (cur != SCREEN_WARNING)
#ifndef EPASS_BIGSCREEN_LITE
                    && (cur != SCREEN_LOCKHINT)
#endif
        ;
    if (s_bar_pill && s_bat_lbl && s_clk_lbl) {
        lv_obj_set_hidden(s_bar_pill, !show_bar);

        if (show_bar) {
            lv_obj_set_style_bg_color(s_bar_pill, ui_color(UI_C_SURFACE), 0);
            lv_obj_set_style_bg_opa(s_bar_pill, 225, 0);
            lv_obj_set_style_border_color(s_bar_pill, ui_color(UI_C_NEUTRAL), 0);
            lv_obj_set_style_border_width(s_bar_pill, S(1), 0);

            static const char *const icons[] = {
                UI_ICON_BATTERY_EMPTY,
                UI_ICON_BATTERY_QUARTER,
                UI_ICON_BATTERY_HALF,
                UI_ICON_BATTERY_THREE_QUARTERS,
                UI_ICON_BATTERY_FULL,
            };
            char btxt[32];
            if (!s_last_bat.present) {
                btxt[0] = '\0';
            } else {
                s_bars = battery_bars(s_last_bat.percent, s_bars);
                if (s_last_bat.charging) {
                    snprintf(btxt, sizeof(btxt), "%s%s", UI_ICON_BOLT, icons[s_bars]);
                } else {
                    snprintf(btxt, sizeof(btxt), "%s", icons[s_bars]);
                }
            }
            if (strcmp(lv_label_get_text(s_bat_lbl), btxt) != 0) {
                lv_label_set_text(s_bat_lbl, btxt);
            }
            lv_obj_set_style_text_color(
                s_bat_lbl,
                s_last_bat.charging ? ui_color(UI_C_SUCCESS)
                                    : ((s_last_bat.present && s_last_bat.percent < 15)
                                           ? ui_color(UI_C_DANGER)
                                           : (ui_theme_current_preset()->is_dark ? lv_color_white() : ui_color(UI_C_TEXT))),
                0);
            lv_obj_set_style_text_color(
                s_clk_lbl,
                ui_theme_current_preset()->is_dark ? lv_color_white() : ui_color(UI_C_TEXT),
                0);

            char hm[16];
            soft_clock_format_hm(hm, sizeof(hm));
            if (strcmp(lv_label_get_text(s_clk_lbl), hm) != 0) {
                lv_label_set_text(s_clk_lbl, hm);
            }
            layout_status_bar();
        }
    }

    /* 2. Low-battery warning */
    if (s_last_bat.present && !s_last_bat.charging && s_last_bat.percent <= 5) {
        s_low_bat_count++;
        if (s_low_bat_count == 5) {
            ui_warning(UI_WARNING_LOW_BATTERY);
        }
    } else {
        s_low_bat_count = 0;
    }

    /* 3. DEBE 64x64 HWC battery overlay during pure video playback (SCREEN_SPINNER) */
    if (s_hwc_manual_override) {
        return;
    }
    if (app_running || cur != SCREEN_SPINNER) {
        bool en = false;
        bsp_disp_hwc_battery_get(&en, NULL, NULL, NULL, NULL);
        if (en) {
            bsp_disp_hwc_battery_set(false, s_last_bat.percent, s_last_bat.charging,
                                     s_last_bat.capacity_reliable, 0xFFFFFFFFUL);
        }
        return;
    }

    bool key_reveal = (bsp_timer_get_us64() < s_hwc_key_reveal_until_us);
    bool low_bat = (s_last_bat.present && !s_last_bat.charging && s_last_bat.percent < 10);
    if (low_bat) {
        s_hwc_blink_phase = !s_hwc_blink_phase;
        bsp_disp_hwc_battery_set(s_hwc_blink_phase, s_last_bat.percent, false,
                                 true, 0xFFFF3333UL);
    } else if (key_reveal && s_last_bat.present) {
        uint32_t col = s_last_bat.charging ? 0xFF33FF88UL : 0xFFFFFFFFUL;
        bsp_disp_hwc_battery_set(true, s_last_bat.percent, s_last_bat.charging,
                                 s_last_bat.capacity_reliable, col);
    } else {
        bool en = false;
        bsp_disp_hwc_battery_get(&en, NULL, NULL, NULL, NULL);
        if (en) {
            bsp_disp_hwc_battery_set(false, s_last_bat.percent, s_last_bat.charging,
                                     s_last_bat.capacity_reliable, 0xFFFFFFFFUL);
        }
    }
}

void ui_status_bar_next_init(void)
{
    bsp_battery_read(&s_last_bat);
    s_bars = battery_bars(s_last_bat.percent, 4);

    lv_obj_t *top = lv_layer_top();
    lv_obj_set_style_bg_opa(top, LV_OPA_TRANSP, 0);

    if (!s_bar_pill) {
        s_bar_pill = lv_obj_create(top);
        lv_obj_remove_style_all(s_bar_pill);
        lv_obj_set_scrollable(s_bar_pill, false);
        lv_obj_set_clickable(s_bar_pill, false);
        lv_obj_set_size(s_bar_pill, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(s_bar_pill, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(s_bar_pill, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(s_bar_pill, S(6), 0);
        lv_obj_set_style_pad_hor(s_bar_pill, S(8), 0);
        lv_obj_set_style_pad_ver(s_bar_pill, S(4), 0);
        lv_obj_set_style_bg_color(s_bar_pill, ui_color(UI_C_SURFACE), 0);
        lv_obj_set_style_bg_opa(s_bar_pill, 225, 0);
        lv_obj_set_style_border_color(s_bar_pill, ui_color(UI_C_NEUTRAL), 0);
        lv_obj_set_style_border_width(s_bar_pill, S(1), 0);
        lv_obj_set_style_radius(s_bar_pill, 0, 0);
        lv_obj_set_pos(s_bar_pill, status_bar_pad_x() + S(8), S(8));
    }

    if (!s_bat_lbl) {
        s_bat_lbl = lv_label_create(s_bar_pill);
        lv_obj_set_style_text_font(s_bat_lbl, font_get(FONT_ICON, UI_BATTERY_SIZE), 0);
        lv_obj_set_style_text_color(s_bat_lbl, lv_color_white(), 0);
        lv_label_set_text(s_bat_lbl, UI_ICON_BATTERY_FULL);
    }

    if (!s_clk_lbl) {
        s_clk_lbl = lv_label_create(s_bar_pill);
        lv_obj_set_style_text_font(s_clk_lbl, font_get(FONT_BODY, UI_FONT_BODY), 0);
        lv_obj_set_style_text_color(s_clk_lbl, lv_color_white(), 0);
        char hm[16];
        soft_clock_format_hm(hm, sizeof(hm));
        lv_label_set_text(s_clk_lbl, hm);
    }

    layout_status_bar();
    if (!s_timer) {
        s_timer = lv_timer_create(status_bar_timer_cb, 1000, NULL);
    }
    status_bar_timer_cb(s_timer);
}

void ui_status_bar_next_destroy(void)
{
    if (s_timer) {
        lv_timer_delete(s_timer);
        s_timer = NULL;
    }
    if (s_bar_pill) {
        lv_obj_delete(s_bar_pill);
        s_bar_pill = NULL;
        s_bat_lbl = NULL;
        s_clk_lbl = NULL;
    }
}

void ui_status_bar_next_refresh(void)
{
    status_bar_timer_cb(s_timer);
}

void ui_battery_init(void)    { ui_status_bar_next_init(); }
void ui_battery_destroy(void) { ui_status_bar_next_destroy(); }
