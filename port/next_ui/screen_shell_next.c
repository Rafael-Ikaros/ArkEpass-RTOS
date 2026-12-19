/*
 * ArkEPass Next-styled Maintenance Terminal (维护终端 Shell)
 * Preserved from legacy UI per user request, accessible from Device Info & Maintenance.
 */

#include "screen_shell_next.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "bsp_ccu.h"
#include "bsp_i2c.h"
#include "cli_shell.h"
#include "syscfg.h"
#include "ui/font_registry.h"
#include "ui/ui_theme.h"
#include "ui_metrics.h"
#include "ui_screens/handoff.h"
#include "ui_screens/screen_manager.h"
#include "ui_screens/screens/screen_common.h"
#include "vfs_storage.h"

static const struct {
    const char *label;
    const char *cmd;
} s_cmds[] = {
    { "系统", "info" },
    { "电池", "bat" },
    { "存储", "df" },
    { "USB",  "usb status" },
    { "网络", "net" },
    { "MPy",  "mpy demo" },
    { "清屏", "clear" },
    { "返回", NULL },
};
enum { CMD_COUNT = (int)(sizeof(s_cmds) / sizeof(s_cmds[0])) };

static struct {
    lv_obj_t *root;
    lv_obj_t *scroll;
    lv_obj_t *log_lbl;
    lv_obj_t *btn[CMD_COUNT];
    lv_obj_t *status;
    int       focus;
    int       return_screen;
    bool      dirty;
    char      transcript[2048];
    size_t    transcript_len;
} s_ui;

static void transcript_append(const char *s)
{
    if (!s || !s[0]) return;
    size_t slen = strlen(s);
    if (s_ui.transcript_len + slen >= sizeof(s_ui.transcript) - 32U) {
        size_t keep = s_ui.transcript_len / 2U;
        memmove(s_ui.transcript, s_ui.transcript + (s_ui.transcript_len - keep), keep);
        s_ui.transcript_len = keep;
    }
    size_t room = sizeof(s_ui.transcript) - 1U - s_ui.transcript_len;
    if (slen > room) slen = room;
    memcpy(s_ui.transcript + s_ui.transcript_len, s, slen);
    s_ui.transcript_len += slen;
    s_ui.transcript[s_ui.transcript_len] = '\0';
    s_ui.dirty = true;
}

static void shell_out_cb(const char *s, void *ctx)
{
    (void)ctx;
    transcript_append(s);
}

static void run_cmd(const char *cmd)
{
    if (!cmd) return;
    if (strcmp(cmd, "clear") == 0) {
        s_ui.transcript[0] = '\0';
        s_ui.transcript_len = 0;
        s_ui.dirty = true;
        return;
    }
    char hdr[80];
    snprintf(hdr, sizeof(hdr), "$ %s\n", cmd);
    transcript_append(hdr);
    cli_shell_process_line(cmd, shell_out_cb, NULL);
}

static void render_focus(void)
{
    for (int i = 0; i < CMD_COUNT; i++) {
        hf_row_selected(s_ui.btn[i], i == s_ui.focus);
    }
}

static void sync_log(void)
{
    if (!s_ui.log_lbl || !s_ui.dirty) return;
    s_ui.dirty = false;
    lv_label_set_text(s_ui.log_lbl, s_ui.transcript[0] ? s_ui.transcript : "(空)");
    lv_obj_update_layout(s_ui.scroll);
    lv_obj_scroll_to_y(s_ui.scroll, LV_COORD_MAX, LV_ANIM_OFF);
}

void screen_shell_set_return(int screen_id)
{
    s_ui.return_screen = screen_id;
}

static void on_enter(lv_event_t *e)
{
    (void)e;
    lv_group_remove_all_objs(screens_group());
    if (s_ui.transcript_len == 0U) {
        syscfg_data_t *c = vfs_get_syscfg();
        char banner[160];
        snprintf(banner, sizeof(banner),
                 "ArkEPass FreeRTOS Console\nRev %s (%s) | ARM926 @ %lu MHz\n",
                 c ? syscfg_board_rev_name(c->board_rev) : "0.6",
                 c ? syscfg_screen_name(c->screen_type) : "laowu",
                 (unsigned long)(bsp_ccu_get_cpu_hz() / 1000000UL));
        transcript_append(banner);
    }
    if (s_ui.status) {
        lv_label_set_text(s_ui.status, bsp_cardkb_probe() ? "CardKB 已连接" : "1/2选命令 3执行 4返回");
    }
    render_focus();
    sync_log();
}

lv_obj_t *screen_shell_create(void)
{
    s_ui.root = ui_screen_root_bare();
    if (s_ui.return_screen <= 0) {
        s_ui.return_screen = SCREEN_SYSINFO;
    }

    lv_obj_t *panel = hf_panel(s_ui.root, 12, 56, 336, 568, ui_theme_is_dark() ? 240 : 248);
    hf_label_unclipped(panel, 12, 10, 160, UI_FONT_HEAD, "维护终端");
    s_ui.status = hf_label_unclipped(panel, 148, 15, 174, UI_FONT_META, "");
    lv_obj_set_style_text_align(s_ui.status, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_style_text_color(s_ui.status, ui_color(UI_C_MUTED), 0);

    /* Scrollable terminal output pane */
    s_ui.scroll = lv_obj_create(panel);
    lv_obj_remove_style_all(s_ui.scroll);
    lv_obj_set_pos(s_ui.scroll, S(10), S(42));
    lv_obj_set_size(s_ui.scroll, S(314), S(396));
    lv_obj_set_style_bg_color(s_ui.scroll, ui_color(UI_C_BG), 0);
    lv_obj_set_style_bg_opa(s_ui.scroll, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_ui.scroll, S(1), 0);
    lv_obj_set_style_border_color(s_ui.scroll, ui_color(UI_C_NEUTRAL), 0);
    lv_obj_set_style_pad_all(s_ui.scroll, S(6), 0);
    lv_obj_set_scroll_dir(s_ui.scroll, LV_DIR_VER);

    s_ui.log_lbl = lv_label_create(s_ui.scroll);
    lv_obj_set_width(s_ui.log_lbl, S(298));
    lv_label_set_long_mode(s_ui.log_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_ui.log_lbl, font_get(FONT_BODY, UI_FONT_META), 0);
    lv_obj_set_style_text_color(s_ui.log_lbl, ui_color(UI_C_TEXT), 0);
    s_ui.dirty = true;
    lv_obj_set_style_text_color(s_ui.log_lbl, ui_color(UI_C_TEXT), 0);
    lv_label_set_text(s_ui.log_lbl, "");

    /* 2x4 quick command buttons */
    for (int i = 0; i < CMD_COUNT; i++) {
        int col = i % 4;
        int row = i / 4;
        int bx = 10 + col * 80;
        int by = 450 + row * 52;
        s_ui.btn[i] = hf_row(panel, bx, by, 74, 44);
        lv_obj_t *lbl = hf_label_unclipped(s_ui.btn[i], 0, 0, 74, UI_FONT_UI, s_cmds[i].label);
        lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
        hf_center_label(lbl, 0, 22);
    }

    lv_obj_add_event_cb(s_ui.root, on_enter, LV_EVENT_SCREEN_LOAD_START, NULL);
    render_focus();
    return s_ui.root;
}

void screen_shell_tick(void)
{
    sync_log();
}

bool screen_shell_key(uint32_t key)
{
    if (key == LV_KEY_ESC) {
        screen_show((screen_id_t)s_ui.return_screen);
        return true;
    }
    if (key == LV_KEY_LEFT) {
        s_ui.focus = (s_ui.focus + CMD_COUNT - 1) % CMD_COUNT;
        render_focus();
        return true;
    }
    if (key == LV_KEY_RIGHT) {
        s_ui.focus = (s_ui.focus + 1) % CMD_COUNT;
        render_focus();
        return true;
    }
    if (key == LV_KEY_ENTER) {
        if (!s_cmds[s_ui.focus].cmd) {
            screen_show((screen_id_t)s_ui.return_screen);
        } else {
            run_cmd(s_cmds[s_ui.focus].cmd);
            sync_log();
        }
        return true;
    }
    return false;
}
