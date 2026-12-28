#pragma once
//
// ui_theme —— 运行时语义色板 + 命名配色方案 (UI 通用)
//
// 颜色不再散落成硬编码 hex，而是按语义角色查表。每套配色方案 (preset) 是一张色表 +
// 一个深/浅标记 (决定 LVGL 基础主题的卡片/文字/滚动条)。切方案时换表并重设 LVGL 主题
// + 重着色所有共享 style，一次 report_style_change 刷新全场。强调色 (primary/warning/
// danger/success) 随方案翻转；中性/背景/文字由方案 + LVGL 主题共同接管。
//
#include <lvgl/lvgl.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    UI_C_PRIMARY = 0, UI_C_PRIMARY_FOCUS,
    UI_C_WARNING,
    UI_C_DANGER,  UI_C_DANGER_FOCUS,
    UI_C_SUCCESS,
    UI_C_ACCENT,          // 焦点高亮 (列表条目聚焦态 / 焦点外框)
    UI_C_NEUTRAL,         // 列表条目底 / 细边框
    UI_C_MUTED,           // 取消/禁用/次要灰
    UI_C_SURFACE,         // 卡片/面板底
    UI_C_INFO,            // SD / 辅助信息角标
    UI_C_ON_ACCENT,       // 强调色底上的文字
    UI_C_BG,              // 屏幕背景
    UI_C_TEXT,            // 主文字
    UI_C_COUNT
} ui_color_role_t;

typedef struct {
    const char *id;
    const char *name;
    const char *code_tag;
    bool        is_dark;
    const char *tile_path;      /* 1x tile filename, e.g. "lone-tile-1x.png" */
    const char *tile_path_2x;   /* 2x tile filename, e.g. "lone-tile-2x.png" */
    uint8_t     glass_opa;      /* Panel glass opacity (0..255) */
    uint8_t     border_opa;     /* Panel border opacity (0..255) */
    uint32_t    accent_secondary;
    uint16_t    splash_bg_rgb565;
    uint16_t    splash_accent_rgb565;
    uint16_t    splash_text_rgb565;
    uint32_t    pal[UI_C_COUNT];
} ui_theme_preset_t;

// 当前方案下该角色的颜色。
lv_color_t ui_color(ui_color_role_t r);

// 配色方案数量 / 名称 / 完整描述器访问器。
#define UI_THEME_MAX_COUNT 16

int                       ui_theme_count(void);
const char               *ui_theme_id(int id);
const char               *ui_theme_name(int id);
int                       ui_theme_current(void);
const char               *ui_theme_active_id(void);
int                       ui_theme_find_by_id(const char *id);
bool                      ui_theme_is_dark(void);
const ui_theme_preset_t  *ui_theme_get_preset(int id);
const ui_theme_preset_t  *ui_theme_current_preset(void);
const char               *ui_theme_code_tag(void);
const char               *ui_theme_tile_path(bool scale_2x);
lv_opa_t                  ui_theme_glass_opa(void);
lv_opa_t                  ui_theme_border_opa(void);
lv_color_t                ui_theme_accent_secondary(void);

// 动态外置主题注册与刷新（扫描 1:/themes/*/ 与 0:/themes/*/）。
void ui_theme_refresh_list(void);
bool ui_theme_register_external(const char *id, const char *display_name);
void ui_theme_set_preset_code_tag(ui_theme_preset_t *preset, const char *tag);
int  ui_theme_scan_external_packs(void);

// 外部主题覆盖钩子（可由平台层提供，读取 1:/themes/<id>/theme.json 覆盖配色，失败静默回退）。
bool ui_theme_load_external_override(ui_theme_preset_t *preset);

// 切方案总入口：换色板 -> 应用外部 theme.json 覆盖(若有) -> 重设 LVGL 默认主题(含中文字体) ->
// 重着色共享 style -> report_style_change。依赖 font_registry，须在 font_registry_init() 之后调用。
// id 越界会被夹到有效范围。
void ui_theme_apply(int id);
bool ui_theme_apply_by_id(const char *id);

#ifdef __cplusplus
}
#endif
