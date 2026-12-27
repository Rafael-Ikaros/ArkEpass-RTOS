#include "ui_theme.h"
#include "font_registry.h"
#include "ui_metrics.h"
#include "ui_screens/styles.h"
#include <string.h>

#define RGB888_TO_565(r, g, b) \
    ((uint16_t)(((((uint32_t)(r) >> 3) & 0x1FU) << 11) | \
                ((((uint32_t)(g) >> 2) & 0x3FU) << 5)  | \
                (((uint32_t)(b) >> 3) & 0x1FU)))

static const ui_theme_preset_t s_presets[] = {
    /* 0: 莱茵生命 · Rhine Lab (浅色实验工业风) */
    {
        .id               = "rhine",
        .name             = "莱茵生命 · Rhine Lab",
        .code_tag         = "RHINE LAB // 01",
        .is_dark          = false,
        .tile_path        = "lone-tile-1x.png",
        .tile_path_2x     = "lone-tile-2x.png",
        .glass_opa        = 245U,
        .border_opa       = 255U,
        .accent_secondary = 0x3A6A8CU,
        .splash_bg_rgb565     = RGB888_TO_565(0xF3, 0xED, 0xE2),
        .splash_accent_rgb565 = RGB888_TO_565(0xE8, 0x72, 0x2A),
        .splash_text_rgb565   = RGB888_TO_565(0x14, 0x13, 0x0F),
        .pal = {
            [UI_C_PRIMARY]       = 0xE8722AU,
            [UI_C_PRIMARY_FOCUS] = 0xF38943U,
            [UI_C_WARNING]       = 0xD18D31U,
            [UI_C_DANGER]        = 0xBE5044U,
            [UI_C_DANGER_FOCUS]  = 0xD45F53U,
            [UI_C_SUCCESS]       = 0x367756U,
            [UI_C_ACCENT]        = 0xE8722AU,
            [UI_C_NEUTRAL]       = 0xD4C9B8U,
            [UI_C_MUTED]         = 0x5B554BU,
            [UI_C_SURFACE]       = 0xFBF8F2U,
            [UI_C_INFO]          = 0x3A6A8CU,
            [UI_C_ON_ACCENT]     = 0xFBF8F2U,
            [UI_C_BG]            = 0xF3EDE2U,
            [UI_C_TEXT]          = 0x14130FU,
        },
    },
    /* 1: 明日方舟 · PRTS (深色罗德岛终端风) */
    {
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
    },
    /* 2: 终末地 · Endfield (浅色 3A 工程蓝图风) */
    {
        .id               = "endfield",
        .name             = "终末地 · Endfield",
        .code_tag         = "ENDFIELD // IND",
        .is_dark          = false,
        .tile_path        = "lone-tile-1x.png",
        .tile_path_2x     = "lone-tile-2x.png",
        .glass_opa        = 244U,
        .border_opa       = 255U,
        .accent_secondary = 0x606670U,
        .splash_bg_rgb565     = RGB888_TO_565(0xEC, 0xEE, 0xF1),
        .splash_accent_rgb565 = RGB888_TO_565(0xE0, 0xB8, 0x00),
        .splash_text_rgb565   = RGB888_TO_565(0x14, 0x15, 0x18),
        .pal = {
            [UI_C_PRIMARY]       = 0xE0B800U,
            [UI_C_PRIMARY_FOCUS] = 0xFFE600U,
            [UI_C_WARNING]       = 0xD98A00U,
            [UI_C_DANGER]        = 0xC93838U,
            [UI_C_DANGER_FOCUS]  = 0xE04E4EU,
            [UI_C_SUCCESS]       = 0x2E8B57U,
            [UI_C_ACCENT]        = 0xE0B800U,
            [UI_C_NEUTRAL]       = 0xC8CDD5U,
            [UI_C_MUTED]         = 0x606670U,
            [UI_C_SURFACE]       = 0xF7F8FAU,
            [UI_C_INFO]          = 0x606670U,
            [UI_C_ON_ACCENT]     = 0x141518U,
            [UI_C_BG]            = 0xECEEF1U,
            [UI_C_TEXT]          = 0x141518U,
        },
    },
    /* 3: 崩坏·星穹铁道 · Star Rail (深色星海列车风) */
    {
        .id               = "starrail",
        .name             = "崩坏·星穹铁道 · Star Rail",
        .code_tag         = "ASTRAL EXPRESS // 03",
        .is_dark          = true,
        .tile_path        = "sable-tile-1x.png",
        .tile_path_2x     = "sable-tile-2x.png",
        .glass_opa        = 232U,
        .border_opa       = 240U,
        .accent_secondary = 0x8EC5FCU,
        .splash_bg_rgb565     = RGB888_TO_565(0x0D, 0x13, 0x26),
        .splash_accent_rgb565 = RGB888_TO_565(0xE6, 0xC7, 0x75),
        .splash_text_rgb565   = RGB888_TO_565(0xF6, 0xEE, 0xD8),
        .pal = {
            [UI_C_PRIMARY]       = 0xE6C775U,
            [UI_C_PRIMARY_FOCUS] = 0xF5DC96U,
            [UI_C_WARNING]       = 0xE8A848U,
            [UI_C_DANGER]        = 0xD64B5AU,
            [UI_C_DANGER_FOCUS]  = 0xEB6574U,
            [UI_C_SUCCESS]       = 0x4EC496U,
            [UI_C_ACCENT]        = 0xE6C775U,
            [UI_C_NEUTRAL]       = 0x2A3658U,
            [UI_C_MUTED]         = 0x91A0BEU,
            [UI_C_SURFACE]       = 0x151D38U,
            [UI_C_INFO]          = 0x8EC5FCU,
            [UI_C_ON_ACCENT]     = 0x0D1326U,
            [UI_C_BG]            = 0x0D1326U,
            [UI_C_TEXT]          = 0xF6EED8U,
        },
    },
    /* 4: 绝区零 · ZZZ (深色街潮荧光绿橙风) */
    {
        .id               = "zzz",
        .name             = "绝区零 · ZZZ",
        .code_tag         = "NEW ERIDU // PROXY",
        .is_dark          = true,
        .tile_path        = "sable-tile-1x.png",
        .tile_path_2x     = "sable-tile-2x.png",
        .glass_opa        = 236U,
        .border_opa       = 245U,
        .accent_secondary = 0xFF5A1FU,
        .splash_bg_rgb565     = RGB888_TO_565(0x14, 0x15, 0x18),
        .splash_accent_rgb565 = RGB888_TO_565(0xC8, 0xF9, 0x00),
        .splash_text_rgb565   = RGB888_TO_565(0xF6, 0xF8, 0xF4),
        .pal = {
            [UI_C_PRIMARY]       = 0xC8F900U,
            [UI_C_PRIMARY_FOCUS] = 0xDBFF4DU,
            [UI_C_WARNING]       = 0xFF5A1FU,
            [UI_C_DANGER]        = 0xF03E3EU,
            [UI_C_DANGER_FOCUS]  = 0xFF5C5CU,
            [UI_C_SUCCESS]       = 0x5CE65CU,
            [UI_C_ACCENT]        = 0xC8F900U,
            [UI_C_NEUTRAL]       = 0x353942U,
            [UI_C_MUTED]         = 0x8F96A3U,
            [UI_C_SURFACE]       = 0x1D1F24U,
            [UI_C_INFO]          = 0xFF5A1FU,
            [UI_C_ON_ACCENT]     = 0x141518U,
            [UI_C_BG]            = 0x141518U,
            [UI_C_TEXT]          = 0xF6F8F4U,
        },
    },
    /* 5: 原神 · Genshin (浅色提瓦特月白鎏金风) */
    {
        .id               = "genshin",
        .name             = "原神 · Genshin",
        .code_tag         = "TEYVAT // ARCHIVE",
        .is_dark          = false,
        .tile_path        = "lone-tile-1x.png",
        .tile_path_2x     = "lone-tile-2x.png",
        .glass_opa        = 246U,
        .border_opa       = 255U,
        .accent_secondary = 0x7A89A6U,
        .splash_bg_rgb565     = RGB888_TO_565(0xF5, 0xF3, 0xEE),
        .splash_accent_rgb565 = RGB888_TO_565(0xB8, 0x98, 0x62),
        .splash_text_rgb565   = RGB888_TO_565(0x38, 0x34, 0x2E),
        .pal = {
            [UI_C_PRIMARY]       = 0xB89862U,
            [UI_C_PRIMARY_FOCUS] = 0xCEAF78U,
            [UI_C_WARNING]       = 0xC48A3BU,
            [UI_C_DANGER]        = 0xB84A4AU,
            [UI_C_DANGER_FOCUS]  = 0xD06060U,
            [UI_C_SUCCESS]       = 0x4E8A6DU,
            [UI_C_ACCENT]        = 0xB89862U,
            [UI_C_NEUTRAL]       = 0xD8D1C4U,
            [UI_C_MUTED]         = 0x7A89A6U,
            [UI_C_SURFACE]       = 0xFCFBF7U,
            [UI_C_INFO]          = 0x7A89A6U,
            [UI_C_ON_ACCENT]     = 0xFCFBF7U,
            [UI_C_BG]            = 0xF5F3EEU,
            [UI_C_TEXT]          = 0x38342EU,
        },
    },
};
#define UI_THEME_COUNT ((int)(sizeof(s_presets) / sizeof(s_presets[0])))

static int               g_id = 0;
static ui_theme_preset_t s_active_preset;
static bool              s_active_inited = false;

__attribute__((weak)) bool ui_theme_load_external_override(ui_theme_preset_t *preset)
{
    (void)preset;
    return false;
}

static const ui_theme_preset_t *active_preset(void)
{
    if (!s_active_inited) {
        s_active_preset = s_presets[g_id];
        s_active_inited = true;
    }
    return &s_active_preset;
}

int         ui_theme_count(void)   { return UI_THEME_COUNT; }
const char *ui_theme_id(int id)    { return (id >= 0 && id < UI_THEME_COUNT) ? s_presets[id].id : ""; }
const char *ui_theme_name(int id)  { return (id >= 0 && id < UI_THEME_COUNT) ? s_presets[id].name : ""; }
int         ui_theme_current(void) { return g_id; }
bool        ui_theme_is_dark(void) { return active_preset()->is_dark; }

const ui_theme_preset_t *ui_theme_get_preset(int id)
{
    if (id < 0 || id >= UI_THEME_COUNT) id = 0;
    return &s_presets[id];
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
    if (id < 0) id = 0;
    if (id >= UI_THEME_COUNT) id = UI_THEME_COUNT - 1;
    g_id = id;
    s_active_preset = s_presets[id];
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
