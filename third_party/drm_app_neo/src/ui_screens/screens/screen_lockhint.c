#include "screen_lockhint.h"
#include "screen_common.h"
#include "ui_metrics.h"
#include "ui/font_registry.h"
#include "ui/ui_theme.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

static struct {
    lv_obj_t *arc;
    lv_obj_t *lock_shackle;
    lv_obj_t *lock_body;
    lv_obj_t *title;
    lv_obj_t *sub;
} ui;

static char s_title[48] = "按键已锁定";
static char s_sub[64]   = "再次长按 KEY1 解除锁定";
static int  s_pct       = 0;
static bool s_warn      = false;

static void apply_state(void)
{
    if (ui.arc) {
        lv_arc_set_value(ui.arc, (int32_t)s_pct);
        lv_obj_set_style_arc_color(ui.arc, ui_color(s_warn ? UI_C_WARNING : UI_C_INFO), LV_PART_INDICATOR);
    }
    lv_color_t lock_col = ui_color(s_warn ? UI_C_WARNING : UI_C_TEXT);
    if (ui.lock_shackle) {
        lv_obj_set_style_border_color(ui.lock_shackle, lock_col, 0);
    }
    if (ui.lock_body) {
        lv_obj_set_style_bg_color(ui.lock_body, lock_col, 0);
    }
    if (ui.title && strcmp(lv_label_get_text(ui.title), s_title) != 0) {
        lv_label_set_text(ui.title, s_title);
    }
    if (ui.sub && strcmp(lv_label_get_text(ui.sub), s_sub) != 0) {
        lv_label_set_text(ui.sub, s_sub);
    }
}

static lv_obj_t *make_lock_label(lv_obj_t *parent, int x, int y, int w, int font_px)
{
    lv_obj_t *lbl = lv_label_create(parent);
    lv_obj_set_pos(lbl, S(x), S(y));
    lv_obj_set_width(lbl, S(w));
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_font(lbl, font_get(FONT_BODY, font_px), 0);
    lv_obj_set_style_text_color(lbl, ui_color(UI_C_TEXT), 0);
    lv_label_set_text(lbl, "");
    return lbl;
}

void screen_lockhint_show_prompt(void)
{
    snprintf(s_title, sizeof(s_title), "按键已锁定");
    snprintf(s_sub, sizeof(s_sub), "再次长按 KEY1 解除锁定");
    s_pct = 0;
    s_warn = false;
    apply_state();
}

void screen_lockhint_show_progress(uint32_t held_ms, uint32_t target_ms)
{
    if (target_ms == 0U) target_ms = 3000U;
    uint32_t clamped = held_ms > target_ms ? target_ms : held_ms;
    uint32_t pct = (clamped * 100U) / target_ms;
    if (pct > 100U) pct = 100U;
    uint32_t held_tenths = clamped / 100U;
    uint32_t target_tenths = target_ms / 100U;

    snprintf(s_title, sizeof(s_title), "按键已锁定");
    snprintf(s_sub, sizeof(s_sub), "按住不放 %lu.%lu / %lu.%lu 秒",
             (unsigned long)(held_tenths / 10U), (unsigned long)(held_tenths % 10U),
             (unsigned long)(target_tenths / 10U), (unsigned long)(target_tenths % 10U));
    s_pct = (int)pct;
    s_warn = false;
    apply_state();
}

void screen_lockhint_show_interrupted(void)
{
    snprintf(s_title, sizeof(s_title), "解锁中断");
    snprintf(s_sub, sizeof(s_sub), "请重新长按 KEY1");
    s_pct = 0;
    s_warn = true;
    apply_state();
}

void screen_lockhint_show_locked(void)
{
    snprintf(s_title, sizeof(s_title), "已锁定");
    snprintf(s_sub, sizeof(s_sub), "长按 KEY1 可解除锁定");
    s_pct = 0;
    s_warn = false;
    apply_state();
}

lv_obj_t *screen_lockhint_create(void)
{
    lv_obj_t *root = ui_screen_root_bare();
    lv_obj_set_style_bg_opa(root, LV_OPA_TRANSP, 0);

    lv_obj_t *panel = lv_obj_create(root);
    lv_obj_remove_style_all(panel);
    lv_obj_set_pos(panel, S(12), S(524));
    lv_obj_set_size(panel, S(336), S(104));
    lv_obj_set_scrollable(panel, false);
    lv_obj_set_style_bg_color(panel, ui_color(UI_C_SURFACE), 0);
    lv_obj_set_style_bg_opa(panel, ui_theme_is_dark() ? 225 : 245, 0);
    lv_obj_set_style_radius(panel, S(14), 0);
    lv_obj_set_style_border_width(panel, S(1), 0);
    lv_obj_set_style_border_color(panel, ui_color(UI_C_MUTED), 0);
    lv_obj_set_style_border_opa(panel, 96, 0);
    lv_obj_set_style_pad_all(panel, 0, 0);

    ui.arc = lv_arc_create(panel);
    lv_obj_remove_style_all(ui.arc);
    lv_obj_set_pos(ui.arc, S(16), S(16));
    lv_obj_set_size(ui.arc, S(72), S(72));
    lv_obj_set_scrollable(ui.arc, false);
    lv_obj_set_clickable(ui.arc, false);
    lv_arc_set_rotation(ui.arc, 270);
    lv_arc_set_bg_angles(ui.arc, 0, 360);
    lv_arc_set_range(ui.arc, 0, 100);
    lv_obj_set_style_arc_width(ui.arc, S(6), LV_PART_MAIN);
    lv_obj_set_style_arc_width(ui.arc, S(6), LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(ui.arc, ui_color(UI_C_MUTED), LV_PART_MAIN);
    lv_obj_set_style_arc_color(ui.arc, ui_color(UI_C_INFO), LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(ui.arc, true, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(ui.arc, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_pad_all(ui.arc, 0, LV_PART_KNOB);

    lv_color_t lock_col = ui_color(s_warn ? UI_C_WARNING : UI_C_TEXT);

    ui.lock_shackle = lv_obj_create(ui.arc);
    lv_obj_remove_style_all(ui.lock_shackle);
    lv_obj_set_size(ui.lock_shackle, S(16), S(14));
    lv_obj_align(ui.lock_shackle, LV_ALIGN_CENTER, 0, -S(8));
    lv_obj_set_style_bg_opa(ui.lock_shackle, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(ui.lock_shackle, S(3), 0);
    lv_obj_set_style_border_side(ui.lock_shackle,
                                 LV_BORDER_SIDE_TOP | LV_BORDER_SIDE_LEFT | LV_BORDER_SIDE_RIGHT, 0);
    lv_obj_set_style_radius(ui.lock_shackle, S(8), 0);
    lv_obj_set_style_border_color(ui.lock_shackle, lock_col, 0);

    ui.lock_body = lv_obj_create(ui.arc);
    lv_obj_remove_style_all(ui.lock_body);
    lv_obj_set_size(ui.lock_body, S(24), S(18));
    lv_obj_align(ui.lock_body, LV_ALIGN_CENTER, 0, S(6));
    lv_obj_set_style_radius(ui.lock_body, S(4), 0);
    lv_obj_set_style_bg_opa(ui.lock_body, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(ui.lock_body, lock_col, 0);

    lv_obj_t *keyhole = lv_obj_create(ui.lock_body);
    lv_obj_remove_style_all(keyhole);
    lv_obj_set_size(keyhole, S(4), S(7));
    lv_obj_set_style_radius(keyhole, S(2), 0);
    lv_obj_set_style_bg_opa(keyhole, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(keyhole, ui_color(UI_C_SURFACE), 0);
    lv_obj_center(keyhole);

    ui.title = make_lock_label(panel, 104, 22, 218, UI_FONT_HEAD);
    ui.sub   = make_lock_label(panel, 104, 56, 218, UI_FONT_BODY);
    lv_obj_set_style_text_color(ui.sub, ui_color(UI_C_MUTED), 0);

    apply_state();
    return root;
}
