#include "ui_theme.h"
#include "font_registry.h"
#include "ui_metrics.h"
#include "ui_screens/styles.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>

#define RGB888_TO_565(r, g, b) \
    ((uint16_t)(((((uint32_t)(r) >> 3) & 0x1FU) << 11) | \
                ((((uint32_t)(g) >> 2) & 0x3FU) << 5)  | \
                (((uint32_t)(b) >> 3) & 0x1FU)))

/* Sole built-in default preset at index 0: 明日方舟 · PRTS (深色罗德岛终端风).
 * All other themes are dynamically discovered from 1:/themes/<id>/ or 0:/themes/<id>/. */
static const ui_theme_preset_t s_builtin_prts = {
    .id               = "prts",
    .name             = "明日方舟 · PRTS",
    .code_tag         = "PRTS // TERMINAL",
    .is_dark          = true,
    .tile_path        = "sable-tile-1x.png",
    .tile_path_2x     = "sable-tile-2x.png",
    .glass_opa        = 230U,
    .border_opa       = 235U,
    .accent_secondary = 0xFFA11FU,
    .splash_bg_rgb565     = RGB888_TO_565(0x0A, 0x0D, 0x13),
    .splash_accent_rgb565 = RGB888_TO_565(0x23, 0xAD, 0xE5),
    .splash_text_rgb565   = RGB888_TO_565(0xE8, 0xEE, 0xF6),
    .pal = {
        [UI_C_PRIMARY]       = 0x23ADE5U,
        [UI_C_PRIMARY_FOCUS] = 0x4BC4F5U,
        [UI_C_WARNING]       = 0xFFA11FU,
        [UI_C_DANGER]        = 0xC93B3BU,
        [UI_C_DANGER_FOCUS]  = 0xE05252U,
        [UI_C_SUCCESS]       = 0x31A37BU,
        [UI_C_ACCENT]        = 0x23ADE5U,
        [UI_C_NEUTRAL]       = 0x253245U,
        [UI_C_MUTED]         = 0x7A8CA5U,
        [UI_C_SURFACE]       = 0x11161FU,
        [UI_C_INFO]          = 0x3F9DFFU,
        [UI_C_ON_ACCENT]     = 0x0A0D13U,
        [UI_C_BG]            = 0x0A0D13U,
        [UI_C_TEXT]          = 0xE8EEF6U,
    },
};

static ui_theme_preset_t s_registry[UI_THEME_MAX_COUNT];
static char              s_reg_ids[UI_THEME_MAX_COUNT][24];
static char              s_reg_names[UI_THEME_MAX_COUNT][64];
static char              s_reg_tags[UI_THEME_MAX_COUNT][48];
static int               s_reg_count = 0;

static int               g_id = 0;
static ui_theme_preset_t s_active_preset;
static char              s_active_code_tag[48];
static bool              s_active_inited = false;

__attribute__((weak)) bool ui_theme_load_external_override(ui_theme_preset_t *preset)
{
    (void)preset;
    return false;
}

__attribute__((weak)) int ui_theme_scan_external_packs(void)
{
    return 0;
}

static void ensure_registry_inited(void)
{
    if (s_reg_count <= 0) {
        s_registry[0] = s_builtin_prts;
        snprintf(s_reg_ids[0], sizeof(s_reg_ids[0]), "%s", s_builtin_prts.id);
        snprintf(s_reg_names[0], sizeof(s_reg_names[0]), "%s", s_builtin_prts.name);
        snprintf(s_reg_tags[0], sizeof(s_reg_tags[0]), "%s", s_builtin_prts.code_tag);
        s_registry[0].id = s_reg_ids[0];
        s_registry[0].name = s_reg_names[0];
        s_registry[0].code_tag = s_reg_tags[0];
        s_reg_count = 1;
    }
}

void ui_theme_set_preset_code_tag(ui_theme_preset_t *preset, const char *tag)
{
    if (!preset || !tag || !tag[0]) return;
    if (preset == &s_active_preset) {
        snprintf(s_active_code_tag, sizeof(s_active_code_tag), "%s", tag);
        preset->code_tag = s_active_code_tag;
        return;
    }
    if (preset >= &s_registry[0] && preset < &s_registry[UI_THEME_MAX_COUNT]) {
        ptrdiff_t idx = preset - &s_registry[0];
        snprintf(s_reg_tags[idx], sizeof(s_reg_tags[idx]), "%s", tag);
        preset->code_tag = s_reg_tags[idx];
    }
}

bool ui_theme_register_external(const char *id, const char *display_name)
{
    ensure_registry_inited();
    if (!id || !id[0]) return false;
    if (strcmp(id, "prts") == 0) return false;
    for (int i = 0; i < s_reg_count; i++) {
        if (strcmp(s_reg_ids[i], id) == 0) {
            return false; /* already registered */
        }
    }
    if (s_reg_count >= UI_THEME_MAX_COUNT) {
        return false;
    }
    int idx = s_reg_count++;
    s_registry[idx] = s_builtin_prts;
    snprintf(s_reg_ids[idx], sizeof(s_reg_ids[idx]), "%s", id);
    snprintf(s_reg_names[idx], sizeof(s_reg_names[idx]), "%s",
             (display_name && display_name[0]) ? display_name : id);
    size_t j = 0U;
    for (; id[j] && j + 1U < sizeof(s_reg_tags[idx]); j++) {
        s_reg_tags[idx][j] = (char)toupper((unsigned char)id[j]);
    }
    s_reg_tags[idx][j] = '\0';
    s_registry[idx].id = s_reg_ids[idx];
    s_registry[idx].name = s_reg_names[idx];
    s_registry[idx].code_tag = s_reg_tags[idx];
    (void)ui_theme_load_external_override(&s_registry[idx]);
    return true;
}

void ui_theme_refresh_list(void)
{
    char prev_id[24];
    const char *cur = (s_reg_count > 0 && g_id >= 0 && g_id < s_reg_count)
        ? s_reg_ids[g_id] : "prts";
    snprintf(prev_id, sizeof(prev_id), "%s", cur);

    s_reg_count = 0;
    ensure_registry_inited();
    (void)ui_theme_scan_external_packs();

    int found = ui_theme_find_by_id(prev_id);
    g_id = (found >= 0) ? found : 0;
}

static const ui_theme_preset_t *active_preset(void)
{
    ensure_registry_inited();
    if (!s_active_inited) {
        if (g_id < 0 || g_id >= s_reg_count) g_id = 0;
        s_active_preset = s_registry[g_id];
        snprintf(s_active_code_tag, sizeof(s_active_code_tag), "%s",
                 s_active_preset.code_tag ? s_active_preset.code_tag : "PRTS // TERMINAL");
        s_active_preset.code_tag = s_active_code_tag;
        s_active_inited = true;
    }
    return &s_active_preset;
}

int ui_theme_count(void)
{
    ensure_registry_inited();
    return s_reg_count;
}

const char *ui_theme_id(int id)
{
    ensure_registry_inited();
    return (id >= 0 && id < s_reg_count) ? s_registry[id].id : "";
}

const char *ui_theme_name(int id)
{
    ensure_registry_inited();
    return (id >= 0 && id < s_reg_count) ? s_registry[id].name : "";
}

int ui_theme_current(void)
{
    ensure_registry_inited();
    if (g_id < 0 || g_id >= s_reg_count) g_id = 0;
    return g_id;
}

const char *ui_theme_active_id(void)
{
    const char *id = ui_theme_id(ui_theme_current());
    return (id && id[0]) ? id : "prts";
}

int ui_theme_find_by_id(const char *id)
{
    ensure_registry_inited();
    if (!id || !id[0]) return -1;
    for (int i = 0; i < s_reg_count; i++) {
        if (strcmp(s_reg_ids[i], id) == 0) {
            return i;
        }
    }
    return -1;
}

bool ui_theme_is_dark(void) { return active_preset()->is_dark; }

const ui_theme_preset_t *ui_theme_get_preset(int id)
{
    ensure_registry_inited();
    if (id == 0) return &s_builtin_prts;
    if (id < 0 || id >= s_reg_count) return &s_builtin_prts;
    return &s_registry[id];
}

const ui_theme_preset_t *ui_theme_current_preset(void)
{
    return active_preset();
}

const char *ui_theme_code_tag(void)
{
    const ui_theme_preset_t *p = active_preset();
    return p->code_tag ? p->code_tag : "";
}

const char *ui_theme_tile_path(bool scale_2x)
{
    const ui_theme_preset_t *p = active_preset();
    return scale_2x ? p->tile_path_2x : p->tile_path;
}

lv_opa_t ui_theme_glass_opa(void)
{
    return (lv_opa_t)active_preset()->glass_opa;
}

lv_opa_t ui_theme_border_opa(void)
{
    return (lv_opa_t)active_preset()->border_opa;
}

lv_color_t ui_theme_accent_secondary(void)
{
    return lv_color_hex(active_preset()->accent_secondary);
}

lv_color_t ui_color(ui_color_role_t r)
{
    if ((unsigned)r >= (unsigned)UI_C_COUNT) return lv_color_hex(0xff00ff);
    return lv_color_hex(active_preset()->pal[r]);
}

void ui_theme_apply(int id)
{
    ensure_registry_inited();
    if (id < 0 || id >= s_reg_count) id = 0;
    g_id = id;
    s_active_preset = s_registry[id];
    snprintf(s_active_code_tag, sizeof(s_active_code_tag), "%s",
             s_active_preset.code_tag ? s_active_preset.code_tag : "PRTS // TERMINAL");
    s_active_preset.code_tag = s_active_code_tag;
    s_active_inited = true;
    (void)ui_theme_load_external_override(&s_active_preset);

    lv_display_t *disp = lv_display_get_default();
    lv_theme_t *th = lv_theme_default_init(
        disp,
        ui_color(UI_C_PRIMARY),
        ui_color(UI_C_ACCENT),
        s_active_preset.is_dark,
        font_get(FONT_BODY, UI_FONT_BODY));   // 中文字体作主题默认字体 -> dropdown 展开列表等默认控件不再豆腐块
    if (disp && th) {
        lv_display_set_theme(disp, th);
        // LVGL 在初次安装主题时会把默认的不透明屏幕样式重新加到底层。
        lv_obj_remove_style_all(lv_display_get_layer_bottom(disp));
        lv_obj_set_style_bg_opa(lv_display_get_layer_bottom(disp), LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_opa(lv_display_get_layer_top(disp), LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_opa(lv_display_get_layer_sys(disp), LV_OPA_TRANSP, 0);
    }

    styles_apply_palette();          // 共享 style 按新表重着色
    lv_obj_report_style_change(NULL); // 刷新全场
}

bool ui_theme_apply_by_id(const char *id)
{
    int idx = ui_theme_find_by_id(id);
    if (idx < 0) {
        ui_theme_apply(0);
        return false;
    }
    ui_theme_apply(idx);
    return true;
}
