#include "screen_settings.h"
#include "screen_common.h"
#include "screen_manager.h"
#include "screen_maintain.h"
#include "next_ui/screen_shell_next.h"
#include "ui_backend.h"
#include "ui_screens/handoff.h"
#include "ui_metrics.h"
#include "ui/font_registry.h"
#include "icons.h"
#ifdef EPASS_RADIO
#include "ui/radio.h"
#endif
#include <stdio.h>
#include <string.h>

enum { BACK, BRIGHTNESS, LOW_BATTERY, SKIP_INTRO, HIDE_OVERLAY, MODE,
       INTERVAL, THEME,
#ifndef EPASS_BIGSCREEN_LITE
       KEY_LOCK, AUTO_LOCK, UNLOCK_HOLD,
#endif
       BOOT_MODE, CLOCK,
#if !EPASS_PLATFORM_F1C
       BLUETOOTH, PACKAGES,
#endif
#ifdef EPASS_RADIO
       FLIGHT, WIFI,
#endif
       USB_MENU, SYSMAINT_APP, SHELL, REBOOT,
       DISPLAY, PLAYBACK, CONNECTIONS, SYSTEM, MAINTENANCE,
       ITEM_COUNT, VISIBLE = 7 };

#ifndef EPASS_BIGSCREEN_LITE
#define SETTINGS_SYNC_LAST UNLOCK_HOLD
#else
#define SETTINGS_SYNC_LAST THEME
#endif

static const struct {
    const char *icon;
    int item;
    int children[VISIBLE - 1];
} menu[VISIBLE] = {
    {LV_SYMBOL_HOME, BACK, {0}},
    {UI_ICON_SUN, BRIGHTNESS, {0}},
    {UI_ICON_IMAGES, DISPLAY, {THEME, BOOT_MODE}},
    {LV_SYMBOL_PLAY, PLAYBACK, {SKIP_INTRO, HIDE_OVERLAY, MODE, INTERVAL}},
    {UI_ICON_MOBILE_SCREEN, CONNECTIONS, {
#if !EPASS_PLATFORM_F1C
#ifdef EPASS_RADIO
        FLIGHT, WIFI,
#endif
        BLUETOOTH,
#endif
        USB_MENU}},
    {UI_ICON_GEAR, SYSTEM, {CLOCK, LOW_BATTERY
#ifndef EPASS_BIGSCREEN_LITE
        , KEY_LOCK, AUTO_LOCK, UNLOCK_HOLD
#endif
    }},
    {LV_SYMBOL_REFRESH, MAINTENANCE, {
#if !EPASS_PLATFORM_F1C
        PACKAGES,
#endif
        SYSMAINT_APP, SHELL, REBOOT}},
};

static const char *const names[] = {
    "返回主菜单", "屏幕亮度", "低电量自动关机", "跳过入场动画", "不显示信息层",
    "切换模式", "自动切换间隔", "主题",
#ifndef EPASS_BIGSCREEN_LITE
    "主界面按键锁", "自动锁定时间", "长按解锁时间",
#endif
    "启动画面", "日期和时间",
#if !EPASS_PLATFORM_F1C
    "蓝牙与设备", "系统与应用更新",
#endif
#ifdef EPASS_RADIO
    "飞行模式", "无线网络",
#endif
    "USB 模式", "系统维护工具", "维护终端", "重启系统",
    "显示与外观", "干员播放", "连接与设备", "系统设置", "系统维护"
};
static const char *const notes[] = {
    "", "屏幕背光档位。", "电量不足时自动关机。", "切换干员时直接进入循环播放。",
    "切换干员时隐藏附加信息层。", "干员之间的切换方式。", "自动切换时的等待时间。",
    "更换所有菜单的配色。",
#ifndef EPASS_BIGSCREEN_LITE
    "开启后主界面按键默认锁定，长按 KEY1 可解锁。",
    "解锁后无操作自动重新锁定的等待时间。",
    "解除主界面按键锁需持续按住 KEY1 的时长。",
#endif
    "选择下次开机风格：简洁 Logo 或 srgnboot BIOS。",
    "设置本机软时钟日期与时间。",
#if !EPASS_PLATFORM_F1C
    "查看设备名、配对新设备或管理已绑定设备。",
    "查看系统和软件版本，安装本地软件包。",
#endif
#ifdef EPASS_RADIO
    "关闭 Wi-Fi、蓝牙和擦身通信，关机后也不广播。", "试连并保存 Wi-Fi，或临时创建热点。",
#endif
    "选择 USB 模式（ePass 管理 / MTP / 串口 / Web 网卡 / 仅充电）。",
    "打开统一维护工具：硬件与屏幕版本切换、存储总览、TF 格式化与恢复出厂。",
    "打开 FreeRTOS 命令行维护终端。",
    "立即同步存储并安全重启设备。"
};
_Static_assert(sizeof(names) / sizeof(names[0]) == ITEM_COUNT, "settings row names");
_Static_assert(sizeof(notes) / sizeof(notes[0]) == DISPLAY, "settings row notes");
static const char *const modes[] = { "顺序播放", "随机播放", "手动切换" };
static const char *const intervals[] = { "1 分钟", "3 分钟", "5 分钟", "10 分钟", "30 分钟" };
#ifndef EPASS_BIGSCREEN_LITE
static const char *const auto_locks[] = { "10 秒", "30 秒", "1 分钟", "3 分钟", "5 分钟" };
static const char *const unlock_holds[] = { "1 秒", "2 秒", "3 秒", "4 秒", "5 秒" };
#endif
static const char *const boot_modes[] = {"简洁 Logo", "srgnboot BIOS"};
extern void ui_backend_launch_sysmaint(void);
static struct {
    lv_obj_t *root, *panel, *row[VISIBLE], *name[VISIBLE], *value[VISIBLE], *note, *count;
    lv_obj_t *track[VISIBLE], *thumb[VISIBLE], *icon[VISIBLE];
    lv_obj_t *heading, *heading_icon;
    lv_obj_t *editor, *number, *fill;
    bool preview;
    int first_control;
    int values[ITEM_COUNT];
    int root_row, sub_row, draft;
    bool in_group;
    int boot_active;
    lv_obj_t *boot_hint;
    ui_usb_menu_t usb_menu;
} ui;

static int group_size(int row)
{
    int n = 1;
    while (n < VISIBLE && menu[row].children[n - 1] != BACK) ++n;
    return n;
}

static int row_item(int row)
{
    if (!ui.in_group) return menu[row].item;
    return row ? menu[ui.root_row].children[row - 1] : BACK;
}

static int selected_item(void)
{
    return row_item(ui.in_group ? ui.sub_row : ui.root_row);
}

static int current(int item)
{
    switch (item) {
    case BRIGHTNESS: return ui_backend_brightness_get();
    case LOW_BATTERY: return ui_backend_lowbat_trip_get();
    case SKIP_INTRO: return ui_backend_no_intro_get();
    case HIDE_OVERLAY: return ui_backend_no_overlay_get();
    case MODE: return ui_backend_sw_mode_get();
    case INTERVAL: return ui_backend_sw_interval_get();
    case THEME: return ui_backend_theme_get();
#ifndef EPASS_BIGSCREEN_LITE
    case KEY_LOCK: return ui_backend_key_lock_get();
    case AUTO_LOCK: return ui_backend_auto_lock_get();
    case UNLOCK_HOLD: return ui_backend_unlock_hold_get();
#endif
    default: return 0;
    }
}

static int maximum(int item)
{
    switch (item) {
    case BRIGHTNESS: return 9;
    case MODE: return 2;
    case INTERVAL: return 4;
    case THEME: return ui_theme_count() - 1;
#ifndef EPASS_BIGSCREEN_LITE
    case AUTO_LOCK: return 4;
    case UNLOCK_HOLD: return 4;
#endif
    case BOOT_MODE: return 1;
    default: return 1;
    }
}

static const char *value_text(int item, int value, char *out, size_t size)
{
    switch (item) {
    case BRIGHTNESS: snprintf(out, size, "%d / 9", value); return out;
    case LOW_BATTERY: case SKIP_INTRO: case HIDE_OVERLAY:
#ifndef EPASS_BIGSCREEN_LITE
    case KEY_LOCK:
#endif
        return value ? "开" : "关";
    case MODE: return modes[LV_CLAMP(0, value, 2)];
    case INTERVAL: return intervals[LV_CLAMP(0, value, 4)];
    case THEME: return ui_theme_name(value);
#ifndef EPASS_BIGSCREEN_LITE
    case AUTO_LOCK: return auto_locks[LV_CLAMP(0, value, 4)];
    case UNLOCK_HOLD: return unlock_holds[LV_CLAMP(0, value, 4)];
#endif
    case BOOT_MODE: return value >= 0 && value <= 1 ? boot_modes[value] : "未知";
#ifdef EPASS_RADIO
    case FLIGHT: return value == -3 ? "失败" : value == -2 ? "切换中" : value < 0 ? "未知" : value ? "开" : "关";
#endif
    case BACK: return "‹";
    default: return "›";
    }
}

static bool update_text(lv_obj_t *label, const char *text)
{
    if (strcmp(lv_label_get_text(label), text) == 0) return false;
    lv_label_set_text(label, text);
    return true;
}

static void render_list(void)
{
    for (int item = BRIGHTNESS; item <= SETTINGS_SYNC_LAST; ++item) ui.values[item] = current(item);
#ifdef EPASS_RADIO
    ui.values[FLIGHT] = radio_flight();
#endif
    int focus = selected_item();
    int rows = ui.in_group ? group_size(ui.root_row) : VISIBLE;
    lv_obj_set_hidden(ui.heading, !ui.in_group);
    lv_obj_set_hidden(ui.heading_icon, !ui.in_group);
    if (ui.in_group) {
        if (update_text(ui.heading, names[menu[ui.root_row].item]))
            hf_center_label(ui.heading, 50, 34);
        if (update_text(ui.heading_icon, menu[ui.root_row].icon))
            hf_center_label(ui.heading_icon, 16, 34);
    }
    for (int i = 0; i < VISIBLE; ++i) {
        lv_obj_set_hidden(ui.row[i], i >= rows);
        if (i >= rows) continue;
        lv_obj_set_y(ui.row[i], S((ui.in_group ? 60 : 12) + 44 * i));
        int item = row_item(i);
        char buf[20];
        lv_obj_set_hidden(ui.icon[i], ui.in_group);
        if (update_text(ui.name[i], ui.in_group && !i ? "返回设置" : names[item]))
            hf_center_label(ui.name[i], ui.in_group ? 10 : 42, 22);
        bool toggle = item >= LOW_BATTERY && item <= HIDE_OVERLAY;
#ifndef EPASS_BIGSCREEN_LITE
        if (item == KEY_LOCK) toggle = true;
#endif
#ifdef EPASS_RADIO
        if (item == FLIGHT) toggle = ui.values[item] >= 0;
#endif
        lv_obj_set_hidden(ui.track[i], !toggle);
        int width = S(toggle ? 93 : 128);
        bool resize = lv_obj_get_style_width(ui.value[i], 0) != width;
        if (resize) lv_obj_set_width(ui.value[i], width);
        if (update_text(ui.value[i], value_text(item, ui.values[item], buf, sizeof(buf))) || resize)
            hf_center_label(ui.value[i], 169, 22);
        if (toggle) {
            bool on = ui.values[item] != 0;
            lv_obj_set_x(ui.thumb[i], S(on ? 14 : 2));
            lv_obj_set_style_bg_color(ui.thumb[i], hf_color(on ? UI_C_INFO : UI_C_MUTED), 0);
            lv_obj_set_style_border_color(ui.track[i], hf_color(on ? UI_C_INFO : UI_C_MUTED), 0);
        }
        hf_row_selected(ui.row[i], item == focus);
    }
    char preview[192] = "";
    const char *note;
    if (focus >= DISPLAY) {
        int items = group_size(ui.root_row) - 1;
        for (int i = 0; i < items; ++i) {
            size_t used = strlen(preview);
            const char *separator = i == 0 ? "" : i == 2 ? "\n" : "、";
            snprintf(preview + used, sizeof(preview) - used, "%s%s",
                     separator, names[menu[ui.root_row].children[i]]);
        }
        note = preview;
    } else {
        note = notes[focus];
    }
    char boot_note[128];
    if (focus == BOOT_MODE) {
        const char *active = value_text(BOOT_MODE, ui.boot_active, NULL, 0);
        snprintf(boot_note, sizeof(boot_note), "当前风格：%s。更改后下次开机生效。", active);
        note = boot_note;
    }
#ifdef EPASS_RADIO
    if (focus == WIFI && ui.values[FLIGHT] != 0)
        note = ui.values[FLIGHT] == 1 ? "请先关闭飞行模式。" : "正在确认无线状态，请稍后重试。";
    if (focus == FLIGHT && ui.values[FLIGHT] == -3) note = "切换失败，轻触重试。";
#endif
    if (focus == USB_MENU) {
        if (ui.usb_menu == UI_USB_MENU_PENDING) note = "正在打开 USB 模式选单…";
        if (ui.usb_menu == UI_USB_MENU_FAILED) note = "无法打开 USB 模式选单。";
    } else if (focus == INTERVAL && current(MODE) == 2) {
        note = "手动切换模式下不会定时切换。";
    }
    lv_obj_set_y(ui.note, S(ui.in_group && rows == VISIBLE ? 373 : 350));
    update_text(ui.note, note);
    char count[20];
    snprintf(count, sizeof(count), "%d / %d", (ui.in_group ? ui.sub_row : ui.root_row) + 1, rows);
    update_text(ui.count, count);
}

static void close_editor(bool restore)
{
    if (ui.preview) {
        if (restore) ui_backend_brightness_apply(ui_backend_brightness_get());
        lv_obj_set_hidden(ui.panel, false);
        ui.preview = false;
    }
    if (ui.editor) { lv_obj_delete(ui.editor); ui.editor = NULL; }
    ui.boot_hint = NULL;
    ui.number = NULL;
    ui.fill = NULL;
}

enum { BRIGHT_TRACK = 308 };

static void paint_brightness(void)
{
    lv_label_set_text_fmt(ui.number, "%d / 9", ui.draft);
    lv_obj_set_width(ui.fill, S(BRIGHT_TRACK * ui.draft / 9));
}

static void open_brightness(void)
{
    lv_obj_set_hidden(ui.panel, true);
    ui.preview = true;
    ui.editor = hf_panel(ui.root, 12, 524, 336, 104, ui_theme_glass_opa());
    hf_label_unclipped(ui.editor, 14, 12, 180, UI_FONT_BODY, "屏幕亮度");
    ui.number = hf_label_unclipped(ui.editor, 180, 12, 142, UI_FONT_BODY, "");
    lv_obj_set_style_text_align(ui.number, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_t *track = lv_obj_create(ui.editor);
    lv_obj_remove_style_all(track);
    lv_obj_set_scrollable(track, false);
    lv_obj_set_clickable(track, false);
    lv_obj_set_pos(track, S(14), S(46));
    lv_obj_set_size(track, S(BRIGHT_TRACK), S(14));
    lv_obj_set_style_bg_color(track, hf_color(UI_C_MUTED), 0);
    lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);
    ui.fill = lv_obj_create(track);
    lv_obj_remove_style_all(ui.fill);
    lv_obj_set_scrollable(ui.fill, false);
    lv_obj_set_clickable(ui.fill, false);
    lv_obj_set_height(ui.fill, S(14));
    lv_obj_set_style_bg_color(ui.fill, hf_color(UI_C_INFO), 0);
    lv_obj_set_style_bg_opa(ui.fill, LV_OPA_COVER, 0);
    paint_brightness();
    hf_label_unclipped(ui.editor, 14, 72, 308, UI_FONT_META, "轻触保存　长按取消");
}

static void open_editor(void)
{
    if (selected_item() == BRIGHTNESS) {
        open_brightness();
        return;
    }
    ui.editor = hf_panel(ui.panel, 0, 0, 326, 458, LV_OPA_COVER);
    hf_label_unclipped(ui.editor, 15, 16, 292, UI_FONT_TITLE, names[selected_item()]);
    int y = 58;
    ui.first_control = lv_obj_get_child_count(ui.editor);
    for (int i = 0; i <= maximum(selected_item()); ++i) {
        char buf[20];
        lv_obj_t *row = hf_row(ui.editor, 8, y + 44*i, 308, 44);
        lv_obj_t *option = hf_label_unclipped(row, 10, 0, 285, UI_FONT_BODY,
                                   value_text(selected_item(), i, buf, sizeof(buf)));
        hf_center_label(option, 10, 22);
        hf_row_selected(row, i == ui.draft);
    }
    if (selected_item() == BOOT_MODE) {
        ui.boot_hint = hf_label(ui.editor, 16, 224, 290, UI_FONT_BODY,
                               "简洁 Logo 为默认档；srgnboot BIOS 显示顶栏与四阶段进度条。下次开机生效。");
        lv_label_set_long_mode(ui.boot_hint, LV_LABEL_LONG_WRAP);
    }
    hf_label_unclipped(ui.editor, 16, 403, 290, UI_FONT_UI, "轻触保存　长按取消");
}

static void move_draft(int step)
{
    int old = ui.draft;
    int next = old + (selected_item() == BRIGHTNESS ? -step : step);
    ui.draft = LV_CLAMP(selected_item() == BRIGHTNESS ? 1 : 0, next, maximum(selected_item()));
    if (old == ui.draft) return;
    if (selected_item() == BRIGHTNESS) {
        paint_brightness();
        ui_backend_brightness_apply(ui.draft);
    } else {
        hf_row_selected(lv_obj_get_child(ui.editor, ui.first_control + old), false);
        hf_row_selected(lv_obj_get_child(ui.editor, ui.first_control + ui.draft), true);
    }
}

static void save(void)
{
    switch (selected_item()) {
    case BRIGHTNESS: ui_backend_brightness_set(ui.draft); break;
    case MODE: ui_backend_sw_mode_set(ui.draft); break;
    case INTERVAL: ui_backend_sw_interval_set(ui.draft); break;
    case THEME:
        ui_backend_theme_set(ui.draft);
        screen_show(SCREEN_SETTINGS);
        break;
#ifndef EPASS_BIGSCREEN_LITE
    case AUTO_LOCK: ui_backend_auto_lock_set(ui.draft); break;
    case UNLOCK_HOLD: ui_backend_unlock_hold_set(ui.draft); break;
#endif
    }
}

bool screen_settings_key(uint32_t key)
{
    if (key == LV_KEY_ESC) {
        if (ui.editor) close_editor(true);
        else if (ui.in_group) ui.in_group = false;
        else { screen_show(SCREEN_MAINMENU); return true; }
    } else if (key == LV_KEY_LEFT || key == LV_KEY_RIGHT) {
        int step = key == LV_KEY_LEFT ? -1 : 1;
        if (ui.editor) { move_draft(step); return true; }
        if (ui.in_group)
            ui.sub_row = LV_CLAMP(0, ui.sub_row + step, group_size(ui.root_row) - 1);
        else
            ui.root_row = LV_CLAMP(0, ui.root_row + step, VISIBLE - 1);
    } else if (key == LV_KEY_ENTER) {
        if (ui.editor) {
            if (selected_item() == BOOT_MODE) {
                if (!ui_backend_boot_mode_save(ui.draft)) {
                    lv_label_set_text(ui.boot_hint, "保存失败，请重试。长按可取消。");
                    return true;
                }
                ui.values[BOOT_MODE] = ui.draft;
            }
            if (selected_item() == BRIGHTNESS) save();
            close_editor(false);
            if (selected_item() != BRIGHTNESS) save();
        } else {
            switch (selected_item()) {
            case BOOT_MODE:
                ui.draft = ui.values[BOOT_MODE] < 0 ? 0 : ui.values[BOOT_MODE];
                open_editor();
                return true;
            case BACK:
                if (!ui.in_group) { screen_show(SCREEN_MAINMENU); return true; }
                ui.in_group = false;
                break;
            case DISPLAY: case PLAYBACK: case CONNECTIONS: case SYSTEM: case MAINTENANCE:
                ui.in_group = true;
                ui.sub_row = 1;
                break;
            case LOW_BATTERY: ui_backend_lowbat_trip_set(!current(LOW_BATTERY)); break;
            case SKIP_INTRO: ui_backend_no_intro_set(!current(SKIP_INTRO)); break;
            case HIDE_OVERLAY: ui_backend_no_overlay_set(!current(HIDE_OVERLAY)); break;
#ifndef EPASS_BIGSCREEN_LITE
            case KEY_LOCK: ui_backend_key_lock_set(!current(KEY_LOCK)); break;
#endif
            case CLOCK: screen_show(SCREEN_CLOCK); return true;
#if !EPASS_PLATFORM_F1C
#ifdef EPASS_RADIO
            case FLIGHT: radio_toggle(); break;
            case WIFI:
                if (radio_flight() == 0) screen_show(SCREEN_WIFI);
                return true;
#endif
            case BLUETOOTH: screen_show(SCREEN_BLUETOOTH); return true;
            case PACKAGES: screen_show(SCREEN_PACKAGES); return true;
#endif
            case USB_MENU: ui.usb_menu = ui_backend_usb_menu_open(); break;
            case SYSMAINT_APP: ui_backend_launch_sysmaint(); return true;
            case SHELL: screen_shell_set_return(SCREEN_SETTINGS); screen_show(SCREEN_SHELL); return true;
            case REBOOT: screen_maintain_open(MAINTAIN_REBOOT); screen_show(SCREEN_MAINTAIN); return true;
            default:
                ui.draft = LV_CLAMP(selected_item() == BRIGHTNESS ? 1 : 0, current(selected_item()), maximum(selected_item()));
                open_editor();
                return true;
            }
        }
    } else return false;
    render_list();
    return true;
}

static void enter(lv_event_t *e)
{
    (void)e;
    lv_group_remove_all_objs(screens_group());
    close_editor(true);
    ui.boot_active = ui_backend_boot_mode_active();
    int saved = ui_backend_boot_mode_last_saved();
    ui.values[BOOT_MODE] = saved < 0 ? ui.boot_active : saved;
    render_list();
}

static lv_obj_t *settings_icon(lv_obj_t *parent, int x, const char *glyph)
{
    lv_obj_t *icon = hf_label_unclipped(parent, x, 0, 26, UI_FONT_BODY, glyph);
    lv_obj_set_style_text_font(icon, font_get(FONT_ICON, UI_FONT_BODY), 0);
    lv_obj_set_style_text_align(icon, LV_TEXT_ALIGN_CENTER, 0);
    return icon;
}

lv_obj_t *screen_settings_create(void)
{
    ui.root = ui_screen_root_bare();
    lv_obj_set_style_bg_opa(ui.root, LV_OPA_TRANSP, 0);
    ui.panel = hf_panel(ui.root, 16, 90, 328, 460, ui_theme_glass_opa());
    ui.heading = hf_label_unclipped(ui.panel, 50, 0, 250, UI_FONT_HEAD, "");
    ui.heading_icon = settings_icon(ui.panel, 16, "");
    ui.editor = NULL;
    for (int i = 0; i < VISIBLE; ++i) {
        ui.row[i] = hf_row(ui.panel, 8, 12 + 44*i, 310, 44);
        ui.icon[i] = settings_icon(ui.row[i], 8, menu[i].icon);
        hf_center_label(ui.icon[i], 8, 22);
        ui.name[i] = hf_label_unclipped(ui.row[i], 10, 0, 167, UI_FONT_BODY, "");
        ui.value[i] = hf_label_unclipped(ui.row[i], 169, 0, 128, UI_FONT_UI, "");
        lv_obj_set_style_text_align(ui.value[i], LV_TEXT_ALIGN_RIGHT, 0);
        ui.track[i] = lv_obj_create(ui.row[i]);
        lv_obj_remove_style_all(ui.track[i]);
        lv_obj_set_scrollable(ui.track[i], false);
        lv_obj_set_clickable(ui.track[i], false);
        lv_obj_set_pos(ui.track[i], S(270), S(15));
        lv_obj_set_size(ui.track[i], S(26), S(14));
        lv_obj_set_style_border_width(ui.track[i], S(1), 0);
        ui.thumb[i] = lv_obj_create(ui.track[i]);
        lv_obj_remove_style_all(ui.thumb[i]);
        lv_obj_set_scrollable(ui.thumb[i], false);
        lv_obj_set_clickable(ui.thumb[i], false);
        lv_obj_set_y(ui.thumb[i], S(2));
        lv_obj_set_size(ui.thumb[i], S(8), S(8));
        lv_obj_set_style_bg_opa(ui.thumb[i], LV_OPA_COVER, 0);
    }
    ui.note = hf_label_unclipped(ui.panel, 16, 350, 285, UI_FONT_BODY, "");
    lv_label_set_long_mode(ui.note, LV_LABEL_LONG_WRAP);
    ui.count = hf_label_unclipped(ui.panel, 222, 418, 84, UI_FONT_META, "");
    lv_obj_set_style_text_align(ui.count, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_add_event_cb(ui.root, enter, LV_EVENT_SCREEN_LOAD_START, NULL);
    render_list();
    return ui.root;
}

void screen_settings_tick(void)
{
    ui_usb_menu_t usb_menu = ui_backend_usb_menu_poll();
    bool changed = false;
    int saved = ui_backend_boot_mode_last_saved();
    if (saved >= 0 && ui.values[BOOT_MODE] != saved) {
        ui.values[BOOT_MODE] = saved;
        changed = true;
    }
#ifdef EPASS_RADIO
    if (ui.values[FLIGHT] != radio_flight()) changed = true;
#endif
    for (int item = BRIGHTNESS; item <= SETTINGS_SYNC_LAST; ++item)
        if (current(item) != ui.values[item]) changed = true;
    if (usb_menu != ui.usb_menu) {
        ui.usb_menu = usb_menu;
        changed = true;
    }
    if (changed) render_list();
}
