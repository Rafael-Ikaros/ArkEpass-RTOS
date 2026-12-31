/*
 * ArkEPass FreeRTOS Next — Dynamic Theme-Adaptive "快速上手" (5-Page Onboarding Guide)
 *
 * Built-in default visual spec is PRTS; when an external theme pack under
 * 1:/themes/<id>/theme.json or 0:/themes/<id>/theme.json provides a "qs"
 * object, its colors, geometry and copy override the defaults cleanly.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

#include "lvgl.h"
#include "bsp_disp.h"
#include "bsp_lradc.h"
#include "bsp_timer.h"
#include "ff.h"
#include "hal_input.h"
#include "icons.h"
#include "plat_soc.h"
#include "prts/prts.h"
#include "syscfg.h"
#include "ui/font_registry.h"
#include "usb_service.h"
#include "utils/cJSON.h"
#include "vfs_storage.h"

extern prts_t g_prts;
extern bool hal_freertos_stop_requested(void);

#define QS_PAGE_COUNT   5
#define QS_WEBUSB_URL   "https:" "//" "rafael-ikaros." "github.io/" "ArkEpass-RTOS/"

#ifndef EPASS_VERSION_STR
#define EPASS_VERSION_STR "1.5.1"
#endif

typedef struct {
    const char *brand_tag;
    const char *intro_lead;
    uint32_t    canvas;
    uint32_t    card;
    uint32_t    card_sub;
    uint32_t    border;
    uint32_t    track;
    uint32_t    accent;
    uint32_t    on_accent;
    uint32_t    accent_soft;
    uint32_t    sec;
    uint32_t    on_sec;
    uint32_t    sec_soft;
    uint32_t    ok;
    uint32_t    ok_soft;
    uint32_t    ink;
    uint32_t    muted;
    int         radius;
    int         stripe_h;
    int         bar_w;
    uint8_t     dual_stripe_mode; /* 0=single accent, 1=Endfield(sec 68% + accent 32%), 2=ZZZ(accent 68% + sec 32%) */
} qs_theme_spec_t;

/* Sole built-in default QuickStart theme spec: PRTS */
static const qs_theme_spec_t k_qs_default_prts = {
    .brand_tag        = "PRTS // TERMINAL SETUP",
    .intro_lead       = "PRTS 神经网络终端已就绪，博士，请确认当前硬件与存储概况：",
    .canvas           = 0x0A0D13U,
    .card             = 0x111822U,
    .card_sub         = 0x16202EU,
    .border           = 0x26384EU,
    .track            = 0x1D2B3DU,
    .accent           = 0x23ADE5U,
    .on_accent        = 0x0A0D13U,
    .accent_soft      = 0x112B3BU,
    .sec              = 0xF0B429U,
    .on_sec           = 0x0A0D13U,
    .sec_soft         = 0x2B2414U,
    .ok               = 0x2ECC71U,
    .ok_soft          = 0x122E22U,
    .ink              = 0xE8EEF6U,
    .muted            = 0x8EA5BCU,
    .radius           = 0,
    .stripe_h         = 3,
    .bar_w            = 3,
    .dual_stripe_mode = 0U,
};

typedef struct {
    qs_theme_spec_t        th_buf;
    const qs_theme_spec_t *th;
    char                   brand_tag_buf[64];
    char                   intro_lead_buf[192];
    char                   active_tid[SYSCFG_THEME_ID_MAX + 1U];

    int      page;
    bool     first_boot;
    bool     running;
    bool     key_test_mode;
    uint8_t  tested_mask;   /* bits 0..4 => KEY0..KEY4 */
    int      last_key_id;   /* -1 or 0..4 */
    bool     k4_exit_armed; /* First KEY4 lights KEY4; second KEY4 exits test */
    int      finish_focus;  /* 0 = Start Pass, 1 = Replay */

    lv_obj_t *root;
    lv_obj_t *hdr_num;
    lv_obj_t *hdr_tag;
    lv_obj_t *prog_bars[QS_PAGE_COUNT];
    lv_obj_t *body;
    lv_obj_t *footer_lbl;

    /* Page 2 live key test widgets */
    lv_obj_t *key_cells[5];
    lv_obj_t *key_test_status;

    /* Page 3 live USB status widgets */
    lv_obj_t *usb_pill;
    lv_obj_t *usb_lbl;

    /* Page 5 action buttons */
    lv_obj_t *btn_start;
    lv_obj_t *btn_replay;

    uint64_t    last_refresh_us;
    epass_key_t prev_raw_key;
    uint32_t    scr_w;
    uint32_t    scr_h;
    int         sc;
} qs_ctx_t;

static bool s_next_launch_first_boot = false;
static int  s_qs_scale = 1;

void quick_start_set_first_boot_mode(bool is_first_boot)
{
    s_next_launch_first_boot = is_first_boot;
}

static const lv_font_t *qs_fdisplay(int sz)
{
    const lv_font_t *f = font_get(FONT_DISPLAY, sz * s_qs_scale);
    return f ? f : lv_font_get_default();
}

static const lv_font_t *qs_ftitle(int sz)
{
    const lv_font_t *f = font_get(FONT_TITLE, sz * s_qs_scale);
    return f ? f : lv_font_get_default();
}

static const lv_font_t *qs_fbody(int sz)
{
    const lv_font_t *f = font_get(FONT_BODY, sz * s_qs_scale);
    return f ? f : lv_font_get_default();
}

static const lv_font_t *qs_ficon(int sz)
{
    const lv_font_t *f = font_get(FONT_ICON, sz * s_qs_scale);
    return f ? f : lv_font_get_default();
}

static lv_obj_t *add_lbl(lv_obj_t *parent, const char *txt, const lv_font_t *font,
                         uint32_t color, int max_w)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, txt ? txt : "");
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    if (max_w > 0) {
        lv_obj_set_width(l, max_w);
        lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    }
    return l;
}

/* Theme-adaptive panel with optional left accent stripe cleanly clipped inside rounded corners */
static lv_obj_t *make_panel(const qs_theme_spec_t *th, lv_obj_t *parent, int w, int px, int py,
                            uint32_t bg, uint32_t border, uint32_t left_accent)
{
    int sc = s_qs_scale;
    lv_obj_t *p = lv_obj_create(parent);
    lv_obj_remove_style_all(p);
    lv_obj_set_size(p, w, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(p, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(p, th->radius * sc, 0);
    if (th->radius > 0) {
        lv_obj_set_style_clip_corner(p, true, 0);
    }
    lv_obj_set_style_border_color(p, lv_color_hex(border), 0);
    lv_obj_set_style_border_width(p, sc, 0);
    lv_obj_set_style_pad_hor(p, px * sc, 0);
    lv_obj_set_style_pad_ver(p, py * sc, 0);
    lv_obj_set_style_pad_row(p, 6 * sc, 0);
    lv_obj_set_flex_flow(p, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollable(p, false);
    if (left_accent != 0U) {
        lv_obj_t *bar = lv_obj_create(p);
        lv_obj_remove_style_all(bar);
        lv_obj_set_ignore_layout(bar, true);
        lv_obj_set_pos(bar, -px * sc, 0);
        lv_obj_set_size(bar, th->bar_w * sc, LV_PCT(100));
        lv_obj_set_style_bg_color(bar, lv_color_hex(left_accent), 0);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    }
    return p;
}

static void add_section_head(const qs_theme_spec_t *th, lv_obj_t *parent, const char *icon_glyph,
                             const char *title, uint32_t accent, int max_w)
{
    int sc = s_qs_scale;
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, max_w, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 8 * sc, 0);
    lv_obj_set_scrollable(row, false);

    if (icon_glyph && icon_glyph[0]) {
        add_lbl(row, icon_glyph, qs_ficon(14), accent, 0);
    }
    add_lbl(row, title, qs_ftitle(15), th->ink, max_w - 24 * sc);
}

static void add_kv_row(const qs_theme_spec_t *th, lv_obj_t *parent,
                       const char *k, const char *v, uint32_t vcol)
{
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(row, false);
    add_lbl(row, k, qs_fbody(13), th->muted, 0);
    add_lbl(row, v, qs_fbody(13), vcol, 0);
}

static void update_key_test_visuals(qs_ctx_t *ctx)
{
    if (ctx->page != 1) return;
    const qs_theme_spec_t *th = ctx->th;
    int sc = ctx->sc;
    for (int i = 0; i < 5; i++) {
        if (!ctx->key_cells[i]) continue;
        bool active = (ctx->last_key_id == i);
        bool tested = ((ctx->tested_mask & (1U << i)) != 0U);
        uint32_t bg = active ? th->accent    : (tested ? th->ok_soft : th->card_sub);
        uint32_t bd = active ? th->accent    : (tested ? th->ok      : th->border);
        uint32_t fg = active ? th->on_accent : (tested ? th->ok      : th->ink);
        lv_obj_set_style_bg_color(ctx->key_cells[i], lv_color_hex(bg), 0);
        lv_obj_set_style_border_color(ctx->key_cells[i], lv_color_hex(bd), 0);
        lv_obj_set_style_border_width(ctx->key_cells[i], (active ? 2 : 1) * sc, 0);
        lv_obj_t *lbl = lv_obj_get_child(ctx->key_cells[i], 0);
        if (lbl) lv_obj_set_style_text_color(lbl, lv_color_hex(fg), 0);
    }
    if (ctx->key_test_status) {
        if (!ctx->key_test_mode) {
            lv_label_set_text(ctx->key_test_status, "按 KEY3 开始 5 键实测");
            lv_obj_set_style_text_color(ctx->key_test_status, lv_color_hex(th->sec), 0);
        } else {
            int cnt = 0;
            for (int i = 0; i < 5; i++) {
                if (ctx->tested_mask & (1U << i)) cnt++;
            }
            char buf[96];
            if (ctx->k4_exit_armed) {
                snprintf(buf, sizeof(buf), "已点亮 %d/5 键 · 再按 KEY4 退出实测", cnt);
            } else if (ctx->last_key_id >= 0) {
                snprintf(buf, sizeof(buf), "刚按下 KEY%d (%d/5) · 按 KEY4 退出", ctx->last_key_id, cnt);
            } else {
                snprintf(buf, sizeof(buf), "实测中 (%d/5) · 任意按键点亮 / KEY4 退出", cnt);
            }
            lv_label_set_text(ctx->key_test_status, buf);
            lv_obj_set_style_text_color(ctx->key_test_status,
                                        lv_color_hex(cnt >= 5 ? th->ok : th->accent), 0);
        }
    }
}

static bool qs_is_light_high_luma_accent(const qs_theme_spec_t *th)
{
    uint32_t c_lum = ((((th->canvas >> 16) & 0xFFU) * 299U) +
                      (((th->canvas >> 8)  & 0xFFU) * 587U) +
                      ((th->canvas & 0xFFU) * 114U)) / 1000U;
    uint32_t a_lum = ((((th->accent >> 16) & 0xFFU) * 299U) +
                      (((th->accent >> 8)  & 0xFFU) * 587U) +
                      ((th->accent & 0xFFU) * 114U)) / 1000U;
    return (c_lum > 180U && a_lum > 170U);
}

static void update_live_page_data(qs_ctx_t *ctx)
{
    const qs_theme_spec_t *th = ctx->th;
    if (ctx->page == 2 && ctx->usb_lbl && ctx->usb_pill) {
        bool cfg_ok = usb_service_is_configured();
        const char *mode = usb_service_mode_name(usb_service_get_mode());
        char buf[80];
        snprintf(buf, sizeof(buf), "USB: %s (%s)", mode ? mode : "EPASS",
                 cfg_ok ? "已连主机" : "未插数据线");
        lv_label_set_text(ctx->usb_lbl, buf);
        lv_obj_set_style_bg_color(ctx->usb_pill, lv_color_hex(cfg_ok ? th->ok_soft : th->accent_soft), 0);
        lv_obj_set_style_border_color(ctx->usb_pill, lv_color_hex(cfg_ok ? th->ok : th->accent), 0);
        /* On light canvases with high-luminance accents (e.g. bright yellow), use th->ink for contrast */
        uint32_t txt_col = cfg_ok ? th->ok : (qs_is_light_high_luma_accent(th) ? th->ink : th->accent);
        lv_obj_set_style_text_color(ctx->usb_lbl, lv_color_hex(txt_col), 0);
    }
}

static void update_finish_buttons(qs_ctx_t *ctx)
{
    if (ctx->page != 4) return;
    const qs_theme_spec_t *th = ctx->th;
    int sc = ctx->sc;
    if (ctx->btn_start) {
        bool sel = (ctx->finish_focus == 0);
        lv_obj_set_style_bg_color(ctx->btn_start, lv_color_hex(sel ? th->accent : th->card), 0);
        lv_obj_set_style_border_color(ctx->btn_start, lv_color_hex(sel ? th->accent : th->border), 0);
        lv_obj_set_style_border_width(ctx->btn_start, (sel ? 2 : 1) * sc, 0);
        lv_obj_t *l = lv_obj_get_child(ctx->btn_start, 0);
        if (l) lv_obj_set_style_text_color(l, lv_color_hex(sel ? th->on_accent : th->ink), 0);
    }
    if (ctx->btn_replay) {
        bool sel = (ctx->finish_focus == 1);
        lv_obj_set_style_bg_color(ctx->btn_replay, lv_color_hex(sel ? th->sec : th->card), 0);
        lv_obj_set_style_border_color(ctx->btn_replay, lv_color_hex(sel ? th->sec : th->border), 0);
        lv_obj_set_style_border_width(ctx->btn_replay, (sel ? 2 : 1) * sc, 0);
        lv_obj_t *l = lv_obj_get_child(ctx->btn_replay, 0);
        if (l) lv_obj_set_style_text_color(l, lv_color_hex(sel ? th->on_sec : th->ink), 0);
    }
}

static void render_page(qs_ctx_t *ctx)
{
    const qs_theme_spec_t *th = ctx->th;
    const int sc = ctx->sc;
    const int pad_x = (sc > 1) ? 36 : 16;
    const int cw = (int)ctx->scr_w - pad_x * 2;
    const int small_rad = (th->radius > 0) ? (((th->radius > 2) ? (th->radius - 2) : 2) * sc) : 0;

    lv_obj_clean(ctx->body);
    lv_obj_scroll_to_y(ctx->body, 0, LV_ANIM_OFF);
    for (int i = 0; i < 5; i++) ctx->key_cells[i] = NULL;
    ctx->key_test_status = NULL;
    ctx->usb_pill = NULL;
    ctx->usb_lbl = NULL;
    ctx->btn_start = NULL;
    ctx->btn_replay = NULL;

    static const char *const k_page_tags[QS_PAGE_COUNT] = {
        "WELCOME // 01",
        "INPUT CHECK // 02",
        "SYNC & APPS // 03",
        "THEME & KEY // 04",
        "RECOVERY // 05",
    };

    char nbuf[16];
    snprintf(nbuf, sizeof(nbuf), "%02d / %02d", ctx->page + 1, QS_PAGE_COUNT);
    lv_label_set_text(ctx->hdr_num, nbuf);
    lv_label_set_text(ctx->hdr_tag, k_page_tags[ctx->page]);

    for (int i = 0; i < QS_PAGE_COUNT; i++) {
        uint32_t col = (i < ctx->page) ? th->sec : (i == ctx->page ? th->accent : th->track);
        lv_obj_set_style_bg_color(ctx->prog_bars[i], lv_color_hex(col), 0);
    }

    switch (ctx->page) {
    case 0: {
        /* Page 1: 01 // 欢迎接入 */
        add_lbl(ctx->body, "01 // 欢迎接入", qs_ftitle(20), th->ink, cw);
        add_lbl(ctx->body, th->intro_lead, qs_fbody(13), th->muted, cw);

        syscfg_data_t *cfg = vfs_get_syscfg();
        const plat_soc_info_t *soc = plat_soc_get_info();
        vfs_status_t vst;
        vfs_storage_get_status(&vst);

        lv_obj_t *c1 = make_panel(th, ctx->body, cw, 14, 12, th->card, th->border, th->accent);
        add_section_head(th, c1, UI_ICON_SHIELD, "设备概况", th->accent, cw - 28 * sc);

        char rev_s[32], scr_s[32], sto_s[48], fw_s[32];
        snprintf(rev_s, sizeof(rev_s), "v%s (%s)",
                 syscfg_board_rev_name(cfg ? cfg->board_rev : EPASS_BOARD_REV_0_6),
                 (soc && soc->soc_id == EPASS_SOC_SUNIV_F1C100S) ? "F1C100s" : "F1C200s");
        snprintf(scr_s, sizeof(scr_s), "%s",
                 syscfg_screen_name(cfg ? cfg->screen_type : EPASS_SCREEN_LAOWU));

        const char *sto_label = "板载存储";
        if (vst.sd_mounted && vst.sd_total_kib > 0U) {
            char sz[28];
            sto_label = "TF 卡";
            vfs_format_kib_pair(vst.sd_free_kib, vst.sd_total_kib, sz, sizeof(sz));
            snprintf(sto_s, sizeof(sto_s), "可用 %s", sz);
        } else if (vst.nand_mounted) {
            char sz[28];
            vfs_format_kib_pair(vst.nand_free_kib, vst.nand_total_kib, sz, sizeof(sz));
            snprintf(sto_s, sizeof(sto_s), "可用 %s", sz);
        } else {
            snprintf(sto_s, sizeof(sto_s), "未挂载");
        }
        snprintf(fw_s, sizeof(fw_s), "v%s", EPASS_VERSION_STR);

        add_kv_row(th, c1, "主板版本", rev_s, th->ink);
        add_kv_row(th, c1, "屏幕驱动", scr_s, th->sec);
        add_kv_row(th, c1, sto_label, sto_s, (vst.sd_mounted || vst.nand_mounted) ? th->ok : th->accent);
        add_kv_row(th, c1, "固件版本", fw_s, th->accent);

        lv_obj_t *c2 = make_panel(th, ctx->body, cw, 14, 12, th->card_sub, th->border, th->sec);
        add_section_head(th, c2, UI_ICON_BOLT, "核心特性", th->sec, cw - 28 * sc);
        add_lbl(c2, "秒级冷启动、60FPS 干员硬解播放、七套官方视觉主题，以及免拆机 A/B 安全升级。",
                qs_fbody(13), th->muted, cw - 28 * sc);

        lv_label_set_text(ctx->footer_lbl, "KEY2 下一页   |   KEY4 跳过向导");
        break;
    }

    case 1: {
        /* Page 2: 02 // 按键操作实测 */
        add_lbl(ctx->body, "02 // 按键操控实测", qs_ftitle(20), th->ink, cw);

        lv_obj_t *c1 = make_panel(th, ctx->body, cw, 14, 10, th->card, th->border, th->accent);
        add_section_head(th, c1, UI_ICON_GEAR, "五键功能定义", th->accent, cw - 28 * sc);
        add_kv_row(th, c1, "KEY1 / KEY2", "上下切换干员或选项", th->ink);
        add_kv_row(th, c1, "KEY3",        "主界面看扩列图 / 菜单确认", th->sec);
        add_kv_row(th, c1, "KEY4",        "主界面进主菜单 / 菜单返回", th->sec);
        add_kv_row(th, c1, "KEY0 (长按)", "长按 0.8s 开关机菜单", th->accent);
        add_lbl(c1, "注：开启「主界面按键锁」后，锁定态将屏蔽所有按键防误触。",
                qs_fbody(12), th->muted, cw - 28 * sc);

        lv_obj_t *c2 = make_panel(th, ctx->body, cw, 14, 10, th->card, th->border, th->sec);
        add_section_head(th, c2, UI_ICON_CHECK, "实时按键高亮测试", th->sec, cw - 28 * sc);

        lv_obj_t *row = lv_obj_create(c2);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, LV_PCT(100), 42 * sc);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_scrollable(row, false);

        static const char *const k_names[5] = { "K0", "K1", "K2", "K3", "K4" };
        int cell_w = ((cw - 28 * sc) - 4 * 5 * sc) / 5;
        for (int i = 0; i < 5; i++) {
            lv_obj_t *b = lv_obj_create(row);
            lv_obj_remove_style_all(b);
            lv_obj_set_size(b, cell_w, 38 * sc);
            lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
            lv_obj_set_style_radius(b, small_rad, 0);
            lv_obj_set_flex_flow(b, LV_FLEX_FLOW_ROW);
            lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            add_lbl(b, k_names[i], qs_fdisplay(18), th->ink, 0);
            ctx->key_cells[i] = b;
        }

        ctx->key_test_status = add_lbl(c2, "", qs_fbody(12), th->sec, cw - 28 * sc);
        update_key_test_visuals(ctx);

        lv_label_set_text(ctx->footer_lbl,
                          ctx->key_test_mode ? "实测中：按任意键点亮  |  KEY4 退出实测"
                                             : "KEY1/2 翻页  |  KEY3 按键实测");
        break;
    }

    case 2: {
        /* Page 3: 03 // 换干员与装应用 */
        add_lbl(ctx->body, "03 // 换干员与装应用", qs_ftitle(20), th->ink, cw);

        /* Live USB badge */
        ctx->usb_pill = make_panel(th, ctx->body, cw, 12, 8, th->accent_soft, th->accent, 0);
        ctx->usb_lbl = add_lbl(ctx->usb_pill, "USB: 检测中...", qs_fbody(13), th->accent, cw - 24 * sc);

        /* WebUSB QR card */
        lv_obj_t *c1 = make_panel(th, ctx->body, cw, 14, 10, th->card, th->border, th->accent);
        add_section_head(th, c1, UI_ICON_SQUARE_ARROW_UP_RIGHT, "WebUSB 在线管理台 (零安装)", th->accent, cw - 28 * sc);

        const int qr_sz = 92 * sc;
        const int qr_pad = 5 * sc;
        const int qr_box_sz = qr_sz + qr_pad * 2;
        const int gap = 10 * sc;
        int left_w = (cw - 28 * sc) - qr_box_sz - gap;
        if (left_w < 110 * sc) left_w = 110 * sc;

        lv_obj_t *qrow = lv_obj_create(c1);
        lv_obj_remove_style_all(qrow);
        lv_obj_set_size(qrow, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(qrow, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(qrow, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(qrow, gap, 0);
        lv_obj_set_scrollable(qrow, false);

        add_lbl(qrow,
                "默认 USB 为 ePass 管理 (EPM)，Chrome/Edge 扫码直连即可在线推干员、装应用与校时。",
                qs_fbody(12), th->ink, left_w);

        lv_obj_t *qbox = lv_obj_create(qrow);
        lv_obj_remove_style_all(qbox);
        lv_obj_set_size(qbox, qr_box_sz, qr_box_sz);
        lv_obj_set_style_bg_color(qbox, lv_color_white(), 0);
        lv_obj_set_style_bg_opa(qbox, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(qbox, small_rad, 0);
        lv_obj_set_style_border_color(qbox, lv_color_hex(th->border), 0);
        lv_obj_set_style_border_width(qbox, sc, 0);
        lv_obj_set_style_pad_all(qbox, qr_pad, 0);
        lv_obj_set_scrollable(qbox, false);

        lv_obj_t *qr = lv_qrcode_create(qbox);
        lv_qrcode_set_size(qr, qr_sz);
        lv_qrcode_set_dark_color(qr, lv_color_hex(0x14130FU));
        lv_qrcode_set_light_color(qr, lv_color_white());
        lv_qrcode_update(qr, QS_WEBUSB_URL, (uint32_t)strlen(QS_WEBUSB_URL));
        lv_obj_center(qr);

        lv_obj_t *c2 = make_panel(th, ctx->body, cw, 14, 10, th->card_sub, th->border, th->sec);
        add_section_head(th, c2, UI_ICON_BOX_ARCHIVE, "多端客户端与云端资源", th->sec, cw - 28 * sc);
        add_lbl(c2,
                "同时提供 Windows / Linux 桌面工具箱与 Android 配套端，内置 1,180 干员库与 14 款云端应用（大体积扩展包推荐装至 TF 卡）。",
                qs_fbody(12), th->muted, cw - 28 * sc);

        update_live_page_data(ctx);
        lv_label_set_text(ctx->footer_lbl, "KEY1 上一页  |  KEY2 下一页");
        break;
    }

    case 3: {
        /* Page 4: 04 // 主题与安全密钥 */
        add_lbl(ctx->body, "04 // 主题与安全密钥", qs_ftitle(20), th->ink, cw);

        lv_obj_t *c1 = make_panel(th, ctx->body, cw, 14, 12, th->card, th->border, th->accent);
        add_section_head(th, c1, UI_ICON_IMAGES, "七套官方视觉主题", th->accent, cw - 28 * sc);
        add_lbl(c1,
                "支持「莱茵生命 / 明日方舟 PRTS / 终末地 / 星穹铁道 / 绝区零 / 原神 / EVA · NERV」七套官方主题，可在刷机定制或「设置 - 显示 - 主题」中免重启即时切换。",
                qs_fbody(13), th->ink, cw - 28 * sc);

        lv_obj_t *c2 = make_panel(th, ctx->body, cw, 14, 12, th->card, th->border, th->sec);
        add_section_head(th, c2, UI_ICON_SHIELD, "主界面按键锁", th->sec, cw - 28 * sc);
        add_lbl(c2,
                "可在系统设置开启，防揣兜误触与误关机。锁定时单击 KEY1 呼出提示，再次长按 KEY1 即可解锁。",
                qs_fbody(13), th->muted, cw - 28 * sc);

        lv_obj_t *c3 = make_panel(th, ctx->body, cw, 14, 12, th->card_sub, th->border, th->ok);
        add_section_head(th, c3, UI_ICON_SHIELD, "内置物理安全密钥", th->ok, cw - 28 * sc);
        add_lbl(c3,
                "应用列表内置「安全密钥」，支持 FIDO2/Passkey 登录、64 组离线密码库自动填表与 TOTP/HOTP 动态验证码。",
                qs_fbody(13), th->ink, cw - 28 * sc);

        lv_label_set_text(ctx->footer_lbl, "KEY1 上一页  |  KEY2 下一页");
        break;
    }

    case 4:
    default: {
        /* Page 5: 05 // 救砖提示与启程 */
        add_lbl(ctx->body, "05 // 救砖提示与启程", qs_ftitle(20), th->ink, cw);

        lv_obj_t *c1 = make_panel(th, ctx->body, cw, 14, 12, th->card, th->border, th->accent);
        add_section_head(th, c1, UI_ICON_FIRE_EXTINGUISHER, "独立 Bootloader 救砖与 OTA", th->accent, cw - 28 * sc);
        add_lbl(c1,
                "开机时按住任意功能键即可进入中文 Bootloader 救砖模式，支持免驱动虚拟 U 盘刷机与 A/B 双槽回滚。\n"
                "日常更新可直接在桌面/网页/手机端执行免拆机 A/B OTA。",
                qs_fbody(13), th->ink, cw - 28 * sc);

        /* Action button 0: Start using pass */
        lv_obj_t *b0 = lv_obj_create(ctx->body);
        lv_obj_remove_style_all(b0);
        lv_obj_set_size(b0, cw, 50 * sc);
        lv_obj_set_style_bg_opa(b0, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(b0, th->radius * sc, 0);
        lv_obj_set_flex_flow(b0, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(b0, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        add_lbl(b0, "开始使用通行证", qs_ftitle(16), th->on_accent, 0);
        ctx->btn_start = b0;

        /* Action button 1: Replay from page 1 */
        lv_obj_t *b1 = lv_obj_create(ctx->body);
        lv_obj_remove_style_all(b1);
        lv_obj_set_size(b1, cw, 44 * sc);
        lv_obj_set_style_bg_opa(b1, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(b1, th->radius * sc, 0);
        lv_obj_set_flex_flow(b1, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(b1, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        add_lbl(b1, "从头再看一遍", qs_fbody(14), th->ink, 0);
        ctx->btn_replay = b1;

        update_finish_buttons(ctx);
        lv_label_set_text(ctx->footer_lbl, "KEY1/2 选择  |  KEY3 确认  |  KEY4 上一页");
        break;
    }
    }
}

static void finish_onboarding(qs_ctx_t *ctx)
{
    syscfg_data_t *cfg = vfs_get_syscfg();
    const char *tid = syscfg_get_active_theme(cfg);
    bool should_play_ceremony = (cfg != NULL && cfg->onboarding_done == 0U && cfg->first_boot_anim_done == 0U);
    if (cfg && cfg->onboarding_done == 0U) {
        cfg->onboarding_done = 1U;
        cfg->first_boot_anim_done = 1U;
        cfg->migration_flags |= SYSCFG_MIG_V150_CEREMONY;
        (void)vfs_save_syscfg();
    }
    if (should_play_ceremony) {
        extern void ui_backend_schedule_theme_launch_anim_by_id(const char *theme_id);
        ui_backend_schedule_theme_launch_anim_by_id(tid);
    }
    ctx->running = false;
}

static void handle_key_event(qs_ctx_t *ctx, hal_key_t k)
{
    /* Page 2 interactive 5-key test mode */
    if (ctx->page == 1 && ctx->key_test_mode) {
        int kid = -1;
        if (k == HAL_KEY_1) kid = 1;
        else if (k == HAL_KEY_2) kid = 2;
        else if (k == HAL_KEY_3) kid = 3;
        else if (k == HAL_KEY_4) kid = 4;

        if (kid == 4) {
            if (ctx->k4_exit_armed) {
                ctx->key_test_mode = false;
                ctx->k4_exit_armed = false;
                render_page(ctx);
                return;
            }
            ctx->tested_mask |= (uint8_t)(1U << 4);
            ctx->last_key_id = 4;
            ctx->k4_exit_armed = true;
            update_key_test_visuals(ctx);
            return;
        }
        if (kid >= 1 && kid <= 3) {
            ctx->tested_mask |= (uint8_t)(1U << kid);
            ctx->last_key_id = kid;
            ctx->k4_exit_armed = false;
            update_key_test_visuals(ctx);
        }
        return;
    }

    /* Page 5 final selection */
    if (ctx->page == QS_PAGE_COUNT - 1) {
        if (k == HAL_KEY_1 || k == HAL_KEY_2) {
            ctx->finish_focus ^= 1;
            update_finish_buttons(ctx);
            return;
        }
        if (k == HAL_KEY_3) {
            if (ctx->finish_focus == 0) {
                finish_onboarding(ctx);
            } else {
                ctx->page = 0;
                ctx->finish_focus = 0;
                render_page(ctx);
            }
            return;
        }
        if (k == HAL_KEY_4) {
            ctx->page = QS_PAGE_COUNT - 2;
            render_page(ctx);
            return;
        }
        return;
    }

    if (k == HAL_KEY_1) {
        if (ctx->page > 0) {
            ctx->page--;
            render_page(ctx);
        }
    } else if (k == HAL_KEY_2) {
        if (ctx->page + 1 < QS_PAGE_COUNT) {
            ctx->page++;
            render_page(ctx);
        }
    } else if (k == HAL_KEY_3) {
        if (ctx->page == 1) {
            ctx->key_test_mode = true;
            ctx->tested_mask = 0;
            ctx->last_key_id = -1;
            ctx->k4_exit_armed = false;
            render_page(ctx);
        } else if (ctx->page + 1 < QS_PAGE_COUNT) {
            ctx->page++;
            render_page(ctx);
        }
    } else if (k == HAL_KEY_4) {
        finish_onboarding(ctx);
    }
}

static bool qs_parse_hex_rgb(const cJSON *obj, const char *key, uint32_t *out)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!it || !cJSON_IsString(it) || !it->valuestring) return false;
    const char *s = it->valuestring;
    if (s[0] == '#') s++;
    else if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
    if (strlen(s) != 6U) return false;
    char *endp = NULL;
    unsigned long v = strtoul(s, &endp, 16);
    if (!endp || *endp != '\0') return false;
    *out = (uint32_t)(v & 0xFFFFFFUL);
    return true;
}

static void qs_load_theme_spec(qs_ctx_t *ctx, const char *tid)
{
    ctx->th_buf = k_qs_default_prts;
    snprintf(ctx->brand_tag_buf, sizeof(ctx->brand_tag_buf), "%s", k_qs_default_prts.brand_tag);
    snprintf(ctx->intro_lead_buf, sizeof(ctx->intro_lead_buf), "%s", k_qs_default_prts.intro_lead);
    ctx->th_buf.brand_tag  = ctx->brand_tag_buf;
    ctx->th_buf.intro_lead = ctx->intro_lead_buf;
    ctx->th = &ctx->th_buf;

    if (!tid || !tid[0]) return;
    char paths[2][96];
    snprintf(paths[0], sizeof(paths[0]), "1:/themes/%s/theme.json", tid);
    snprintf(paths[1], sizeof(paths[1]), "0:/themes/%s/theme.json", tid);

    FIL fil;
    bool opened = false;
    for (int i = 0; i < 2; i++) {
        if (f_open(&fil, paths[i], FA_READ) == FR_OK) {
            opened = true;
            break;
        }
    }
    if (!opened) return;

    FSIZE_t fsz = f_size(&fil);
    if (fsz == 0U || fsz > 8192U) {
        f_close(&fil);
        return;
    }
    char *buf = (char *)malloc((size_t)fsz + 1U);
    if (!buf) {
        f_close(&fil);
        return;
    }
    UINT br = 0;
    FRESULT fr = f_read(&fil, buf, (UINT)fsz, &br);
    f_close(&fil);
    if (fr != FR_OK || br != (UINT)fsz) {
        free(buf);
        return;
    }
    buf[br] = '\0';

    cJSON *root = cJSON_Parse(buf);
    free(buf);
    if (!root || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return;
    }

    const cJSON *qs = cJSON_GetObjectItemCaseSensitive(root, "qs");
    if (qs && cJSON_IsObject(qs)) {
        const cJSON *bt = cJSON_GetObjectItemCaseSensitive(qs, "brand_tag");
        if (bt && cJSON_IsString(bt) && bt->valuestring && bt->valuestring[0]) {
            snprintf(ctx->brand_tag_buf, sizeof(ctx->brand_tag_buf), "%s", bt->valuestring);
        }
        const cJSON *il = cJSON_GetObjectItemCaseSensitive(qs, "intro_lead");
        if (il && cJSON_IsString(il) && il->valuestring && il->valuestring[0]) {
            snprintf(ctx->intro_lead_buf, sizeof(ctx->intro_lead_buf), "%s", il->valuestring);
        }
        (void)qs_parse_hex_rgb(qs, "canvas",      &ctx->th_buf.canvas);
        (void)qs_parse_hex_rgb(qs, "card",        &ctx->th_buf.card);
        (void)qs_parse_hex_rgb(qs, "card_sub",    &ctx->th_buf.card_sub);
        (void)qs_parse_hex_rgb(qs, "border",      &ctx->th_buf.border);
        (void)qs_parse_hex_rgb(qs, "track",       &ctx->th_buf.track);
        (void)qs_parse_hex_rgb(qs, "accent",      &ctx->th_buf.accent);
        (void)qs_parse_hex_rgb(qs, "on_accent",   &ctx->th_buf.on_accent);
        (void)qs_parse_hex_rgb(qs, "accent_soft", &ctx->th_buf.accent_soft);
        (void)qs_parse_hex_rgb(qs, "sec",         &ctx->th_buf.sec);
        (void)qs_parse_hex_rgb(qs, "on_sec",      &ctx->th_buf.on_sec);
        (void)qs_parse_hex_rgb(qs, "sec_soft",    &ctx->th_buf.sec_soft);
        (void)qs_parse_hex_rgb(qs, "ok",          &ctx->th_buf.ok);
        (void)qs_parse_hex_rgb(qs, "ok_soft",     &ctx->th_buf.ok_soft);
        (void)qs_parse_hex_rgb(qs, "ink",         &ctx->th_buf.ink);
        (void)qs_parse_hex_rgb(qs, "muted",       &ctx->th_buf.muted);

        const cJSON *n;
        n = cJSON_GetObjectItemCaseSensitive(qs, "radius");
        if (n && cJSON_IsNumber(n) && n->valueint >= 0 && n->valueint <= 16) {
            ctx->th_buf.radius = n->valueint;
        }
        n = cJSON_GetObjectItemCaseSensitive(qs, "stripe_h");
        if (n && cJSON_IsNumber(n) && n->valueint >= 1 && n->valueint <= 8) {
            ctx->th_buf.stripe_h = n->valueint;
        }
        n = cJSON_GetObjectItemCaseSensitive(qs, "bar_w");
        if (n && cJSON_IsNumber(n) && n->valueint >= 1 && n->valueint <= 8) {
            ctx->th_buf.bar_w = n->valueint;
        }
        n = cJSON_GetObjectItemCaseSensitive(qs, "dual_stripe_mode");
        if (n && cJSON_IsNumber(n) && n->valueint >= 0 && n->valueint <= 2) {
            ctx->th_buf.dual_stripe_mode = (uint8_t)n->valueint;
        }
    }
    cJSON_Delete(root);
}

int app_quick_start_main(void)
{
    qs_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));

    syscfg_data_t *cfg = vfs_get_syscfg();
    const char *tid = syscfg_get_active_theme(cfg);
    snprintf(ctx.active_tid, sizeof(ctx.active_tid), "%s", tid);
    qs_load_theme_spec(&ctx, ctx.active_tid);
    const qs_theme_spec_t *th = ctx.th;

    ctx.page = 0;
    ctx.first_boot = s_next_launch_first_boot;
    s_next_launch_first_boot = false;
    ctx.running = true;
    ctx.last_key_id = -1;
    ctx.prev_raw_key = EPASS_KEY_NONE;

    hal_input_t input;
    (void)hal_input_init(&input);

    bsp_disp_layer_enable(2, true);
    bsp_disp_commit();

    uint32_t sw = DISP_SAFE_WIDTH, sh = DISP_SAFE_HEIGHT;
    bsp_disp_get_safe_size(&sw, &sh);
    s_qs_scale = (sw >= 640U) ? 2 : 1;
    ctx.scr_w = sw;
    ctx.scr_h = sh;
    ctx.sc = s_qs_scale;

    const int sc = ctx.sc;
    const int W = (int)sw;
    const int H = (int)sh;
    const int pad_x = (sc > 1) ? 36 : 16;
    const int cw = W - pad_x * 2;
    const int stripe_h = th->stripe_h * sc;
    const int hdr_h = 58 * sc + stripe_h;
    const int prog_h = 10 * sc;
    const int ftr_h = 44 * sc;
    const int body_y = hdr_h + prog_h + 2 * sc;
    const int body_h = H - body_y - ftr_h;

    lv_obj_t *scr = lv_screen_active();
    lv_obj_remove_style_all(scr);
    lv_obj_set_style_bg_color(scr, lv_color_hex(th->canvas), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(scr, false);

    ctx.root = lv_obj_create(scr);
    lv_obj_remove_style_all(ctx.root);
    lv_obj_set_size(ctx.root, W, H);
    lv_obj_set_style_bg_color(ctx.root, lv_color_hex(th->canvas), 0);
    lv_obj_set_style_bg_opa(ctx.root, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(ctx.root, false);

    /* Theme-styled header */
    lv_obj_t *hdr = lv_obj_create(ctx.root);
    lv_obj_remove_style_all(hdr);
    lv_obj_set_pos(hdr, 0, 0);
    lv_obj_set_size(hdr, W, hdr_h);
    lv_obj_set_style_bg_color(hdr, lv_color_hex(th->card), 0);
    lv_obj_set_style_bg_opa(hdr, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(hdr, lv_color_hex(th->border), 0);
    lv_obj_set_style_border_width(hdr, sc, 0);
    lv_obj_set_style_border_side(hdr, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_scrollable(hdr, false);

    /* Top signature accent band (single or dual-segment for Endfield / ZZZ) */
    if (th->dual_stripe_mode == 1U || th->dual_stripe_mode == 2U) {
        int split_w = (W * 68) / 100;
        uint32_t left_c  = (th->dual_stripe_mode == 1U) ? th->sec    : th->accent;
        uint32_t right_c = (th->dual_stripe_mode == 1U) ? th->accent : th->sec;

        lv_obj_t *ts1 = lv_obj_create(hdr);
        lv_obj_remove_style_all(ts1);
        lv_obj_set_pos(ts1, 0, 0);
        lv_obj_set_size(ts1, split_w, stripe_h);
        lv_obj_set_style_bg_color(ts1, lv_color_hex(left_c), 0);
        lv_obj_set_style_bg_opa(ts1, LV_OPA_COVER, 0);

        lv_obj_t *ts2 = lv_obj_create(hdr);
        lv_obj_remove_style_all(ts2);
        lv_obj_set_pos(ts2, split_w, 0);
        lv_obj_set_size(ts2, W - split_w, stripe_h);
        lv_obj_set_style_bg_color(ts2, lv_color_hex(right_c), 0);
        lv_obj_set_style_bg_opa(ts2, LV_OPA_COVER, 0);
    } else {
        lv_obj_t *ts = lv_obj_create(hdr);
        lv_obj_remove_style_all(ts);
        lv_obj_set_pos(ts, 0, 0);
        lv_obj_set_size(ts, W, stripe_h);
        lv_obj_set_style_bg_color(ts, lv_color_hex(th->accent), 0);
        lv_obj_set_style_bg_opa(ts, LV_OPA_COVER, 0);
    }

    /* Left vertical brand indicator bar */
    lv_obj_t *hstripe = lv_obj_create(hdr);
    lv_obj_remove_style_all(hstripe);
    lv_obj_set_pos(hstripe, 0, stripe_h);
    lv_obj_set_size(hstripe, (th->bar_w + 2) * sc, hdr_h - stripe_h);
    lv_obj_set_style_bg_color(hstripe, lv_color_hex(th->accent), 0);
    lv_obj_set_style_bg_opa(hstripe, LV_OPA_COVER, 0);

    lv_obj_t *hleft = lv_obj_create(hdr);
    lv_obj_remove_style_all(hleft);
    lv_obj_set_pos(hleft, pad_x, stripe_h + 7 * sc);
    lv_obj_set_size(hleft, cw - 90 * sc, hdr_h - stripe_h - 12 * sc);
    lv_obj_set_flex_flow(hleft, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(hleft, 2 * sc, 0);
    lv_obj_set_scrollable(hleft, false);

    uint32_t brand_col = qs_is_light_high_luma_accent(th) ? th->sec : th->accent;
    add_lbl(hleft, th->brand_tag, qs_fdisplay(13), brand_col, 0);
    ctx.hdr_tag = add_lbl(hleft, "WELCOME // 01", qs_fdisplay(17), th->ink, 0);

    ctx.hdr_num = add_lbl(hdr, "01 / 05", qs_fdisplay(26), th->ink, 0);
    lv_obj_align(ctx.hdr_num, LV_ALIGN_RIGHT_MID, -pad_x, stripe_h / 2 + 1 * sc);

    /* 5-segment progress track */
    lv_obj_t *pbar = lv_obj_create(ctx.root);
    lv_obj_remove_style_all(pbar);
    lv_obj_set_pos(pbar, pad_x, hdr_h + 3 * sc);
    lv_obj_set_size(pbar, cw, 5 * sc);
    lv_obj_set_flex_flow(pbar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(pbar, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(pbar, false);

    const int seg_w = (cw - (QS_PAGE_COUNT - 1) * 4 * sc) / QS_PAGE_COUNT;
    const int seg_r = (th->radius > 0) ? (2 * sc) : 0;
    for (int i = 0; i < QS_PAGE_COUNT; i++) {
        lv_obj_t *seg = lv_obj_create(pbar);
        lv_obj_remove_style_all(seg);
        lv_obj_set_size(seg, seg_w, 4 * sc);
        lv_obj_set_style_radius(seg, seg_r, 0);
        lv_obj_set_style_bg_opa(seg, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(seg, lv_color_hex(th->track), 0);
        ctx.prog_bars[i] = seg;
    }

    /* Main content column */
    ctx.body = lv_obj_create(ctx.root);
    lv_obj_remove_style_all(ctx.body);
    lv_obj_set_pos(ctx.body, 0, body_y);
    lv_obj_set_size(ctx.body, W, body_h);
    lv_obj_set_style_pad_hor(ctx.body, pad_x, 0);
    lv_obj_set_style_pad_ver(ctx.body, 10 * sc, 0);
    lv_obj_set_style_pad_row(ctx.body, 9 * sc, 0);
    lv_obj_set_flex_flow(ctx.body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollable(ctx.body, true);
    lv_obj_set_scrollbar_mode(ctx.body, LV_SCROLLBAR_MODE_AUTO);

    /* Footer bar */
    lv_obj_t *ftr = lv_obj_create(ctx.root);
    lv_obj_remove_style_all(ftr);
    lv_obj_set_pos(ftr, 0, H - ftr_h);
    lv_obj_set_size(ftr, W, ftr_h);
    lv_obj_set_style_bg_color(ftr, lv_color_hex(th->card), 0);
    lv_obj_set_style_bg_opa(ftr, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(ftr, lv_color_hex(th->border), 0);
    lv_obj_set_style_border_width(ftr, sc, 0);
    lv_obj_set_style_border_side(ftr, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_flex_flow(ftr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(ftr, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(ftr, false);

    ctx.footer_lbl = add_lbl(ftr, "", qs_fbody(12), th->muted, 0);

    render_page(&ctx);
    lv_timer_handler();

    uint32_t rev = cfg ? cfg->board_rev : EPASS_BOARD_REV_0_6;

    while (ctx.running && !hal_freertos_stop_requested()) {
        if (ctx.page == 1 && ctx.key_test_mode) {
            epass_key_t raw = bsp_lradc_poll_key(rev);
            if (raw == EPASS_KEY_0 && ctx.prev_raw_key != EPASS_KEY_0) {
                ctx.tested_mask |= (uint8_t)(1U << 0);
                ctx.last_key_id = 0;
                ctx.k4_exit_armed = false;
                update_key_test_visuals(&ctx);
            }
            ctx.prev_raw_key = raw;
        } else {
            ctx.prev_raw_key = EPASS_KEY_NONE;
        }

        hal_input_event_t ev;
        while (hal_input_next_event(&input, &ev)) {
            if (ev.pressed && !ev.repeat) {
                handle_key_event(&ctx, ev.key);
                if (!ctx.running) break;
            }
        }

        uint64_t now_us = bsp_timer_get_us64();
        if (now_us - ctx.last_refresh_us >= 500000ULL) {
            ctx.last_refresh_us = now_us;
            update_live_page_data(&ctx);
        }

        lv_timer_handler();
        vTaskDelay(pdMS_TO_TICKS(16));
    }

    hal_input_destroy(&input);
    return 0;
}
