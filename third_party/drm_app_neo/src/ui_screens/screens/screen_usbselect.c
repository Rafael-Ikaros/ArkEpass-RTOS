#include "screen_usbselect.h"

#include "apps/apps.h"
#include "screen_common.h"
#include "screen_manager.h"
#include "styles.h"
#include "ui_metrics.h"
#include "icons.h"
#include "ui/uix_session.h"
#include "ui/ui_theme.h"
#include "dialog_controls.h"

#include <stdio.h>
#include <string.h>

#define EPASS_EPM_URL "https://epm.iccmc.cc"
#define EPASS_WEB_URL "http://192.168.7.1"

static const struct {
    uint32_t choice;
    const char *text;
} options[] = {
    {UIX_USB_CHOICE_EPASS, "ePass 管理"},
    {UIX_USB_CHOICE_MTP, "文件传输"},
    {UIX_USB_CHOICE_FIDO, "串口终端"},
    {UIX_USB_CHOICE_RNDIS, "Web 网卡"},
    {UIX_USB_CHOICE_CHARGE_ONLY, "仅充电"},
};
enum { OPTION_COUNT = sizeof(options) / sizeof(options[0]) };

static struct {
    lv_obj_t *summary;
    lv_obj_t *title;
    lv_obj_t *hint;
    lv_obj_t *brief_title;
    lv_obj_t *brief_body;
    lv_obj_t *qr_box;
    lv_obj_t *qr_img;
    hf_menu_item_t items[OPTION_COUNT];
    lv_obj_t *marks[OPTION_COUNT];
    uint32_t session_id;
    uint32_t func_mask;
    screen_id_t return_screen;
} self;

static uint32_t current_mode_bit(void)
{
    return (self.func_mask >> UIX_USB_CURRENT_SHIFT) & UIX_USB_MODE_MASK;
}

static void show_brief(uint32_t choice)
{
    const char *title = "";
    const char *body = "";
    const char *qr_url = NULL;
    if (!self.brief_body) return;
    switch (choice) {
    case UIX_USB_CHOICE_EPASS:
        title = "ePass 设备管理";
        body = "通过 WebUSB 连接官方管理页面：\nhttps://epm.iccmc.cc\n可管理干员、文件与终端。";
        qr_url = EPASS_EPM_URL;
        break;
    case UIX_USB_CHOICE_MTP:
        title = "文件 / MTP";
        body = "插入后，电脑会把数据盘当成移动磁盘，可以直接拷入、拷出文件。";
        break;
    case UIX_USB_CHOICE_FIDO:
        title = "串口终端 (CDC)";
        body = "将 USB 口切换为虚拟串口控制台，可在电脑串口工具直接输入 FreeRTOS 调试命令。";
        break;
    case UIX_USB_CHOICE_RNDIS:
        title = "Web 网卡 (RNDIS)";
        body = "启用 USB 网卡后，在电脑浏览器访问：\nhttp://192.168.7.1\n可截屏、对时与管理干员。";
        qr_url = EPASS_WEB_URL;
        break;
    case UIX_USB_CHOICE_CHARGE_ONLY:
        title = "仅充电";
        body = "只为本机充电。";
        break;
    }
    lv_label_set_text(self.brief_title, title);
    lv_label_set_text(self.brief_body, body);
    lv_obj_set_width(self.brief_body, S(qr_url ? 168 : 306));
    if (qr_url && self.qr_img) {
        lv_qrcode_update(self.qr_img, qr_url, (uint32_t)strlen(qr_url));
    }
    lv_obj_set_flag(self.qr_box, LV_OBJ_FLAG_HIDDEN, qr_url == NULL);
}

static void apply_options(void)
{
    if (!self.summary) return;
    uint32_t mask = self.func_mask & UIX_USB_MODE_MASK;
    if (!mask) mask = UIX_USB_MODE_MASK;
    uint32_t selected = current_mode_bit();
    bool manual = (self.func_mask & UIX_USB_SELECT_MANUAL) != 0;
    int summary_height = manual ? 49 : 76;
    int count = 0;
    for (int i = 0; i < OPTION_COUNT; ++i)
        if (mask & (1u << options[i].choice)) ++count;
    int first = dialog_choices_top(count);
    lv_obj_set_height(self.summary, S(summary_height));
    lv_obj_set_y(self.summary, S(first - 12 - summary_height));
    lv_obj_set_flag(self.hint, LV_OBJ_FLAG_HIDDEN, manual);
    int visible = 0;
    for (int i = 0; i < OPTION_COUNT; ++i) {
        uint32_t bit = 1u << options[i].choice;
        bool enabled = (mask & bit) != 0;
        lv_obj_set_flag(self.items[i].row, LV_OBJ_FLAG_HIDDEN, !enabled);
        lv_obj_set_flag(self.marks[i], LV_OBJ_FLAG_HIDDEN, !(enabled && (selected & bit)));
        if (enabled) {
            hf_menu_item_place(&self.items[i], first + visible * UI_MENU_ROW_STEP, visible + 1);
            ++visible;
        }
    }
    if (manual) {
        lv_label_set_text(self.title, "USB 模式");
    } else if (selected & mask) {
        lv_label_set_text(self.title, "切换 USB 模式？");
        lv_label_set_text(self.hint, "返回或等待可保留当前模式");
    } else {
        lv_label_set_text(self.title, "检测到 USB 连接");
        lv_label_set_text(self.hint, "请选择 USB 模式");
    }
}

static void focus_choices(void)
{
    lv_group_t *group = screens_group();
    lv_group_remove_all_objs(group);
    lv_group_set_editing(group, false);
    uint32_t selected = current_mode_bit();
    lv_obj_t *current = NULL;
    for (int i = 0; i < OPTION_COUNT; ++i) {
        lv_obj_t *row = self.items[i].row;
        if (lv_obj_has_flag(row, LV_OBJ_FLAG_HIDDEN)) continue;
        lv_group_add_obj(group, row);
        if (selected & (1u << options[i].choice)) current = row;
    }
    if (current) lv_group_focus_obj(current);
    lv_obj_t *focused = lv_group_get_focused(group);
    for (int i = 0; i < OPTION_COUNT; ++i)
        if (self.items[i].row == focused) show_brief(options[i].choice);
}

static void on_enter(lv_event_t *e)
{
    (void)e;
    focus_choices();
}

void screen_usbselect_dismiss(void)
{
    self.session_id = 0;
    if (screens_current() == SCREEN_USBSELECT) screen_show(self.return_screen);
}

static void finish(uix_state_t state, uint32_t choice)
{
    uix_session_finish(self.session_id, state, choice);
    screen_usbselect_dismiss();
}

static void on_pick(lv_event_t *e)
{
    uint32_t choice = (uint32_t)(uintptr_t)lv_event_get_user_data(e);
    finish(UIX_CONFIRMED, choice);
}

static void on_brief_focus(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_FOCUSED) return;
    show_brief((uint32_t)(uintptr_t)lv_event_get_user_data(e));
}

void screen_usbselect_escape(void)
{
    finish(UIX_DENIED, 0);
}

lv_obj_t *screen_usbselect_create(void)
{
    lv_obj_t *root = ui_screen_root_bare();
    self.summary = hf_panel(root, UI_MENU_X, 0, UI_MENU_WIDTH, 76, 241);
    dialog_icon(self.summary, UI_ICON_MOBILE_SCREEN);
    self.title = hf_label(self.summary, 42, 15, 152, UI_FONT_HEAD, "");
    self.hint = hf_label(self.summary, 14, 47, 176, UI_FONT_META, "");
    for (int i = 0; i < OPTION_COUNT; ++i) {
        dialog_choice_create(&self.items[i], root, options[i].text, on_pick,
                             (void *)(uintptr_t)options[i].choice);
        lv_obj_add_event_cb(self.items[i].row, on_brief_focus, LV_EVENT_FOCUSED,
                            (void *)(uintptr_t)options[i].choice);
        self.marks[i] = hf_corner_icon(self.items[i].row, UI_ICON_CHECK);
    }

    lv_obj_t *brief = hf_panel(root, 12, 428, 336, 196, ui_theme_is_dark() ? 225 : 245);
    self.brief_title = hf_label(brief, 15, 14, 306, UI_FONT_HEAD, "");
    self.brief_body = hf_label(brief, 15, 46, 306, UI_FONT_BODY, "");
    lv_label_set_long_mode(self.brief_body, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_line_space(self.brief_body, S(2), 0);
    lv_label_set_recolor(self.brief_body, true);
    self.qr_box = lv_obj_create(brief);
    lv_obj_remove_style_all(self.qr_box);
    lv_obj_remove_flag(self.qr_box, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(self.qr_box, S(190), S(48));
    lv_obj_set_size(self.qr_box, S(132), S(132));
    lv_obj_set_style_bg_color(self.qr_box, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(self.qr_box, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(self.qr_box, S(8), 0);
    lv_obj_t *qr = lv_qrcode_create(self.qr_box);
    self.qr_img = qr;
    lv_qrcode_set_size(qr, S(116));
    lv_qrcode_set_dark_color(qr, lv_color_black());
    lv_qrcode_set_light_color(qr, lv_color_white());
    lv_qrcode_update(qr, EPASS_EPM_URL, (uint32_t)strlen(EPASS_EPM_URL));
    lv_obj_center(qr);
    lv_obj_add_flag(self.qr_box, LV_OBJ_FLAG_HIDDEN);

    apply_options();
    lv_obj_add_event_cb(root, on_enter, LV_EVENT_SCREEN_LOAD_START, NULL);
    return root;
}

void screen_usbselect_show(uint32_t session_id, uint32_t func_mask)
{
    if (screens_current() != SCREEN_USBSELECT) self.return_screen = screens_current();
    self.session_id = session_id;
    self.func_mask = func_mask;
    apply_options();
    dialog_show(SCREEN_USBSELECT, self.summary, focus_choices);
}
