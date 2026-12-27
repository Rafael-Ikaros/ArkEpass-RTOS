#include "screen_mainmenu.h"
#include "screen_common.h"
#include "screen_manager.h"
#include "handoff.h"
#include "ui_metrics.h"
#include "ui_screens/row_cache.h"
#ifdef EPASS_BIGSCREEN_LITE
#include "epass_apps/epass_apps_rtos.h"

static const struct {
    const char *name, *title, *detail;
    screen_id_t page;
    epass_app_id_t app_id;
} entries[] = {
    {"拓竹副屏", "Bambu Lab 监控", "实时状态、温度进度与相机流。", SCREEN_MAINMENU, EPASS_APP_BAMBU_PANEL},
    {"电脑投屏", "USB / 局域网副屏", "60FPS H.264 硬解与免驱投屏。", SCREEN_MAINMENU, EPASS_APP_USB_CAST},
    {"设置", "设备偏好", "调节亮度、主题、时钟与 USB 模式。", SCREEN_SETTINGS, EPASS_APP_NONE},
    {"系统维护", "维护与更新", "硬件屏幕切换、OTA 与恢复出厂。", SCREEN_MAINMENU, EPASS_APP_SYSTEM_MAINTENANCE},
    {"设备", "设备信息", "查看存储、电源与系统状态。", SCREEN_SYSINFO, EPASS_APP_NONE},
};
#else
static const struct { const char *name, *title, *detail; screen_id_t page; } entries[] = {
    {"干员", "选择展示内容", "浏览与切换设备中的干员。", SCREEN_OPLIST},
    {"扩列图", "个人展示", "查看用于个人展示的扩列图。", SCREEN_DISPLAYIMG},
#if !EPASS_PLATFORM_F1C
    {"擦身通信", "交换名片", "与附近的通行证交换像素徽章和签名。", SCREEN_STREETPASS},
#endif
    {"应用", "应用入口", "进入设备应用列表。", SCREEN_APPLIST},
    {"文件", "本地文件", "浏览设备存储中的文件。", SCREEN_FILEMANAGER},
    {"设置", "设备偏好", "调节亮度、播放方式与主题。", SCREEN_SETTINGS},
    {"设备", "设备信息", "查看存储、电源与系统信息。", SCREEN_SYSINFO},
    {"关于", "ArkEPass RTOS", "开源电子通行证固件与项目信息。", SCREEN_ABOUT},
};
#endif
enum { COUNT = sizeof(entries) / sizeof(entries[0]) };
static int current;
static hf_menu_item_t items[COUNT];
static lv_obj_t *window, *track, *title, *detail, *counter;
static int32_t focus_y;
static lv_obj_t *unread_dot, *unread_label;
static uint32_t displayed_unread;
enum { FOCUS_BORDER = 2 };

static lv_obj_t *container(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_set_scrollable(obj, false);
    lv_obj_set_pos(obj, S(x), S(y));
    lv_obj_set_size(obj, S(w), S(h));
    return obj;
}

static void move_track(void *obj, int32_t y) { lv_obj_set_y(obj, y); }

static void create_unread_badge(lv_obj_t *row)
{
    displayed_unread = 0;
    unread_dot = container(row, 0, 9, 20, 20);
    lv_obj_set_style_radius(unread_dot, S(10), 0);
    lv_obj_set_style_bg_color(unread_dot, lv_color_hex(0xd93636), 0);
    lv_obj_set_style_bg_opa(unread_dot, LV_OPA_COVER, 0);
    unread_label = hf_label_unclipped(unread_dot, 0, 0, 20, UI_FONT_META, "");
    lv_obj_set_style_text_color(unread_label, lv_color_white(), 0);
    lv_obj_set_style_text_align(unread_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_hidden(unread_dot, true);
}

void screen_mainmenu_set_unread(uint32_t count)
{
    if (!unread_dot || count == displayed_unread) return;
    displayed_unread = count;
    lv_obj_set_hidden(unread_dot, !count);
    if (count) {
        int width = count > 99 ? 34 : count > 9 ? 26 : 20;
        lv_obj_set_x(unread_dot, S(164 - width));
        lv_obj_set_width(unread_dot, S(width));
        lv_obj_set_width(unread_label, S(width));
        if (count > 99) lv_label_set_text(unread_label, "99+");
        else lv_label_set_text_fmt(unread_label, "%u", (unsigned)count);
        hf_center_label(unread_label, 0, 10);
    }
    menu_row_cache_content_changed(lv_obj_get_parent(unread_dot));
}

static lv_area_t focus_area(lv_obj_t *obj, int y)
{
    lv_area_t area;
    lv_obj_get_coords(obj, &area);
    area.y1 += y;
    area.y2 = area.y1 + S(UI_MENU_ROW_HEIGHT) - 1;
    return area;
}

static void invalidate_edges(lv_obj_t *obj, int y)
{
    lv_area_t a = focus_area(obj, y);
    const int inset = S(FOCUS_BORDER) - 1;
    const lv_area_t edges[] = {
        {a.x1, a.y1, a.x2, a.y1 + inset}, {a.x1, a.y2 - inset, a.x2, a.y2},
        {a.x1, a.y1 + inset + 1, a.x1 + inset, a.y2 - inset - 1},
        {a.x2 - inset, a.y1 + inset + 1, a.x2, a.y2 - inset - 1},
    };
    for (size_t i = 0; i < sizeof(edges) / sizeof(edges[0]); ++i)
        lv_obj_invalidate_area(obj, &edges[i]);
}

static void move_focus(void *obj, int32_t y)
{
    if (obj != window || focus_y == y) return;
    invalidate_edges(obj, focus_y);
    focus_y = y;
    invalidate_edges(obj, focus_y);
}

static void draw_focus(lv_event_t *event)
{
    if (menu_row_cache_draws_focus(lv_event_get_target_obj(event))) return;
    lv_draw_rect_dsc_t border;
    lv_draw_rect_dsc_init(&border);
    border.bg_opa = LV_OPA_TRANSP;
    border.border_width = S(FOCUS_BORDER);
    const ui_theme_preset_t *th = ui_theme_current_preset();
    border.border_color = ui_color(th->is_dark ? UI_C_ACCENT : UI_C_TEXT);
    lv_area_t area = focus_area(lv_event_get_target_obj(event), focus_y);
    lv_draw_rect(lv_event_get_layer(event), &border, &area);
}

static void slide(lv_obj_t *obj, lv_anim_exec_xcb_t move, int from, int y, unsigned ms)
{
    lv_anim_delete(obj, move);
    if (ms && from != y) {
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, obj);
        lv_anim_set_exec_cb(&a, move);
        lv_anim_set_values(&a, from, y);
        lv_anim_set_duration(&a, ms);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
        lv_anim_start(&a);
    } else move(obj, y);
}

static void select_entry(int index, bool animate)
{
    menu_row_cache_selection_changed(current, index);
    current = index;
    int top = LV_CLAMP(0, index - 2, COUNT - 5);
    int y = -S(UI_MENU_ROW_STEP * top);
    slide(track, move_track, lv_obj_get_y(track), y, animate ? 160 : 0);
    slide(window, move_focus, focus_y, S((index - top) * UI_MENU_ROW_STEP), animate ? 120 : 0);
    for (int i = 0; i < COUNT; ++i)
        hf_menu_item_select(&items[i], i == index);
    lv_label_set_text(title, entries[index].title);
    lv_label_set_text(detail, entries[index].detail);
    lv_label_set_text_fmt(counter, "%02d / %02d", index + 1, COUNT);
}

lv_obj_t *screen_mainmenu_create(void)
{
    lv_obj_t *root = ui_screen_root();
    hf_logo(root, 168, 8, 180);
    window = container(root, UI_MENU_X, UI_TOUCH_TOP, UI_MENU_WIDTH, 4 * UI_MENU_ROW_STEP + UI_MENU_ROW_HEIGHT);
    focus_y = 0;
    lv_obj_add_event_cb(window, draw_focus, LV_EVENT_DRAW_POST, NULL);
    track = container(window, 0, 0, UI_MENU_WIDTH, COUNT * UI_MENU_ROW_STEP);
    lv_obj_t *rows[COUNT];
    for (int i = 0; i < COUNT; ++i) {
        hf_menu_item_create(&items[i], track, 0, entries[i].name);
        hf_menu_item_place(&items[i], i * UI_MENU_ROW_STEP, i + 1);
        lv_obj_set_style_outline_width(items[i].row, 0, LV_STATE_CHECKED);
        rows[i] = items[i].row;
        if (entries[i].page == SCREEN_STREETPASS) create_unread_badge(rows[i]);
    }
    const ui_theme_preset_t *th = ui_theme_current_preset();
    lv_obj_t *brief = hf_panel(root, 152, 392, 196, 122, ui_theme_glass_opa());
    title = hf_label_unclipped(brief, 15, 10, 162, UI_FONT_HEAD, "");
    detail = hf_label_unclipped(brief, 15, 43, 162, UI_FONT_BODY, "");
    counter = hf_label_unclipped(brief, 15, 95, 162, UI_FONT_META, "");
    lv_obj_set_style_text_align(counter, LV_TEXT_ALIGN_RIGHT, 0);
    menu_row_cache_bind(root, window, track, rows, COUNT, &current, &focus_y,
                        S(FOCUS_BORDER), ui_color(th->is_dark ? UI_C_ACCENT : UI_C_TEXT));
    select_entry(current, false);
    return root;
}

bool screen_mainmenu_key(uint32_t key)
{
    if (key == LV_KEY_LEFT && current > 0) select_entry(current - 1, true);
    if (key == LV_KEY_RIGHT && current + 1 < COUNT) select_entry(current + 1, true);
#ifdef EPASS_BIGSCREEN_LITE
    if (key == LV_KEY_ENTER) {
        if (entries[current].app_id != EPASS_APP_NONE) {
            (void)epass_apps_request_launch(entries[current].app_id, NULL);
        } else {
            screen_show(entries[current].page);
        }
    }
    /* Stay on Main Menu on ESC in big-screen lite mode (no blank spinner screen) */
#else
    if (key == LV_KEY_ENTER) screen_show(entries[current].page);
    if (key == LV_KEY_ESC) screen_show(SCREEN_SPINNER);
#endif
    return true;
}

lv_obj_t *screen_about_create(void)
{
    lv_obj_t *root = ui_screen_root();
    lv_obj_t *panel = hf_panel(root, 16, 148, 328, 344, 240);
    hf_logo(panel, 20, 12, 150);
    hf_label(panel, 20, 88, 286, UI_FONT_TITLE, "ArkEPass RTOS");
    hf_label(panel, 20, 126, 286, UI_FONT_BODY, "by Rafael-Ikaros (c) 2026");
    lv_obj_t *link = hf_label(panel, 20, 156, 286, UI_FONT_BODY, "Rafael-Ikaros/ArkEpass-RTOS");
    lv_obj_set_style_text_color(link, ui_color(UI_C_INFO), 0);
    lv_obj_t *statement = hf_label(panel, 20, 184, 286, UI_FONT_BODY,
        "基于 FreeRTOS 构建的电子通行证开源固件，面向多种嵌入式显示终端打造。支持流畅硬件视频解码、动态应用扩展与 A/B 双槽安全升级。");
    lv_obj_set_style_text_line_space(statement, S(2), 0);
    lv_obj_t *back = hf_row(panel, 20, 284, 286, 44);
    hf_row_selected(back, true);
    hf_center_label(hf_label(back, 12, 0, 250, UI_FONT_UI, "返回主菜单"), 12, 22);
    return root;
}
