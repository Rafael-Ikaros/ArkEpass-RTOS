/*
 * ArkEPass FreeRTOS Next — Rewritten "快速上手" (Quick Start & First-Boot Onboarding)
 *
 * Pure vector LVGL 9.6 Next-styled 7-page interactive tutorial tailored to
 * F1C200s v0.6 + FreeRTOS Next (zero legacy Buildroot JPG screenshots).
 *
 * Supports:
 *  - Automatic first-boot launch when syscfg.onboarding_done == 0
 *  - Manual re-launch anytime from the Apps list
 *  - Interactive 5-key hardware test mode (Page 2)
 *  - Live USB mode / connection status (Page 5)
 *  - Live hardware self-test: NAND, RAM, DMA pool, Battery, Cedrus VE (Page 6)
 */

#include <malloc.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

#include "lvgl.h"
#include "bsp_disp.h"
#include "bsp_dma_pool.h"
#include "bsp_lradc.h"
#include "bsp_spinand.h"
#include "bsp_timer.h"
#include "hal_input.h"
#include "hal_run.h"
#include "plat_soc.h"
#include "prts/prts.h"
#include "syscfg.h"
#include "ui/font_registry.h"
#include "usb_service.h"
#include "vfs_storage.h"

extern prts_t g_prts;
extern bool hal_freertos_stop_requested(void);

#define QS_PAGE_COUNT 7
#define QS_DOWNLOAD_URL "https://github.com/Rafael-Ikaros/ArkEpass-RTOS/releases"

/* Sable Ops Next palette */
#define QS_BG_MAIN      0x0B1018U
#define QS_BG_CARD      0x141E2DU
#define QS_BG_CARD_ALT  0x1A2638U
#define QS_BG_PILL      0x1E2D42U
#define QS_BORDER       0x2A3B52U
#define QS_ACCENT       0x29B6F6U
#define QS_ACCENT_DIM   0x123850U
#define QS_AMBER        0xFFB74DU
#define QS_GREEN        0x66BB6AU
#define QS_GREEN_BG     0x153620U
#define QS_TEXT_PRI     0xF1F5F9U
#define QS_TEXT_SEC     0x94A3B8U
#define QS_TEXT_MUTED   0x64748BU

typedef struct {
    int  page;
    bool first_boot;
    bool running;
    bool key_test_mode;
    uint8_t tested_mask; /* bits 0..4 => KEY0..KEY4 */
    int  last_key_id;    /* -1 or 0..4 */
    int  finish_focus;   /* 0 = Start Pass, 1 = Restart Tutorial */

    lv_obj_t *root;
    lv_obj_t *hdr_badge;
    lv_obj_t *hdr_step;
    lv_obj_t *prog_bars[QS_PAGE_COUNT];
    lv_obj_t *body;
    lv_obj_t *footer_lbl;

    /* Page 2 live key widgets */
    lv_obj_t *key_badges[5];
    lv_obj_t *key_test_banner;
    lv_obj_t *key_test_status;

    /* Page 5 live USB widget */
    lv_obj_t *usb_status_lbl;
    lv_obj_t *usb_status_pill;

    /* Page 6 live diag widgets */
    lv_obj_t *diag_bat_lbl;
    lv_obj_t *diag_mem_lbl;

    /* Page 7 buttons */
    lv_obj_t *btn_start;
    lv_obj_t *btn_replay;

    uint64_t last_refresh_us;
    epass_key_t prev_raw_key;
    uint64_t key3_test_hold_us;
    uint32_t scr_w;
    uint32_t scr_h;
    int      sc;
} qs_ctx_t;

static bool s_next_launch_first_boot = false;
static int  s_qs_scale = 1;

void quick_start_set_first_boot_mode(bool is_first_boot)
{
    s_next_launch_first_boot = is_first_boot;
}

static const lv_font_t *qs_font_title(int sz)
{
    const lv_font_t *f = font_get(FONT_TITLE, sz * s_qs_scale);
    return f ? f : lv_font_get_default();
}

static const lv_font_t *qs_font_body(int sz)
{
    const lv_font_t *f = font_get(FONT_BODY, sz * s_qs_scale);
    return f ? f : lv_font_get_default();
}

static void qs_mark_onboarding_done(qs_ctx_t *ctx)
{
    syscfg_data_t *cfg = vfs_get_syscfg();
    if (cfg && cfg->onboarding_done == 0U) {
        cfg->onboarding_done = 1U;
        (void)vfs_save_syscfg();
        printf("[quick_start] onboarding_done saved = 1\n");
    }
    (void)ctx;
}

static lv_obj_t *make_card(lv_obj_t *parent, int w, int pad_x, int pad_y, uint32_t bg, uint32_t border)
{
    lv_obj_t *c = lv_obj_create(parent);
    lv_obj_remove_style_all(c);
    lv_obj_set_size(c, w, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(c, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(c, lv_color_hex(border), 0);
    lv_obj_set_style_border_width(c, s_qs_scale, 0);
    lv_obj_set_style_radius(c, 12 * s_qs_scale, 0);
    lv_obj_set_style_pad_hor(c, pad_x * s_qs_scale, 0);
    lv_obj_set_style_pad_ver(c, pad_y * s_qs_scale, 0);
    lv_obj_set_style_pad_row(c, 6 * s_qs_scale, 0);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollable(c, false);
    return c;
}

static lv_obj_t *add_lbl(lv_obj_t *parent, const char *txt, const lv_font_t *font,
                         uint32_t color, int max_w)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, txt);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    if (max_w > 0) {
        lv_obj_set_width(l, max_w);
        lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    }
    return l;
}

static void add_kv_row(lv_obj_t *parent, const char *k, const char *v, uint32_t vcolor)
{
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 8 * s_qs_scale, 0);

    (void)add_lbl(row, k, qs_font_body(13), QS_TEXT_SEC, 0);
    lv_obj_t *vl = add_lbl(row, v, qs_font_body(13), vcolor, 0);
    lv_obj_set_flex_grow(vl, 1);
    lv_obj_set_style_text_align(vl, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_long_mode(vl, LV_LABEL_LONG_DOT);
}

static void update_finish_buttons(qs_ctx_t *ctx)
{
    if (!ctx->btn_start || !ctx->btn_replay) return;
    bool sel0 = (ctx->finish_focus == 0);
    lv_obj_set_style_bg_color(ctx->btn_start, lv_color_hex(sel0 ? QS_ACCENT : QS_BG_CARD), 0);
    lv_obj_set_style_border_color(ctx->btn_start, lv_color_hex(sel0 ? 0x81D4FAU : QS_BORDER), 0);
    lv_obj_set_style_border_width(ctx->btn_start, (sel0 ? 2 : 1) * s_qs_scale, 0);
    lv_obj_t *l0 = lv_obj_get_child(ctx->btn_start, 0);
    if (l0) lv_obj_set_style_text_color(l0, lv_color_hex(sel0 ? 0x06101AU : QS_TEXT_PRI), 0);

    lv_obj_set_style_bg_color(ctx->btn_replay, lv_color_hex(!sel0 ? QS_ACCENT_DIM : QS_BG_CARD), 0);
    lv_obj_set_style_border_color(ctx->btn_replay, lv_color_hex(!sel0 ? QS_ACCENT : QS_BORDER), 0);
    lv_obj_set_style_border_width(ctx->btn_replay, (!sel0 ? 2 : 1) * s_qs_scale, 0);
    lv_obj_t *l1 = lv_obj_get_child(ctx->btn_replay, 0);
    if (l1) lv_obj_set_style_text_color(l1, lv_color_hex(!sel0 ? QS_TEXT_PRI : QS_TEXT_SEC), 0);
}

static void update_key_test_visuals(qs_ctx_t *ctx)
{
    static const char *const k_names[5] = {
        "KEY0  电源键（长按 0.8 秒弹出电源菜单）",
        "KEY1  左 / 上翻 · 切干员列表",
        "KEY2  右 / 下翻 · 切干员列表",
        "KEY3  确认 / 打开主菜单",
        "KEY4  返回 / 取消",
    };
    int tested = 0;
    for (int i = 0; i < 5; i++) {
        bool ok = (ctx->tested_mask & (1U << i)) != 0U;
        if (ok) tested++;
        if (!ctx->key_badges[i]) continue;
        bool active = (ctx->last_key_id == i);
        uint32_t bg = active ? 0x1D4D2DU : (ok ? QS_GREEN_BG : QS_BG_CARD);
        uint32_t bd = active ? QS_GREEN : (ok ? 0x2E7D32U : QS_BORDER);
        lv_obj_set_style_bg_color(ctx->key_badges[i], lv_color_hex(bg), 0);
        lv_obj_set_style_border_color(ctx->key_badges[i], lv_color_hex(bd), 0);
        lv_obj_set_style_border_width(ctx->key_badges[i], (active ? 2 : 1) * s_qs_scale, 0);
        lv_obj_t *st = lv_obj_get_child(ctx->key_badges[i], 1);
        if (st) {
            lv_label_set_text(st, ok ? "OK" : "--");
            lv_obj_set_style_text_color(st, lv_color_hex(ok ? QS_GREEN : QS_TEXT_MUTED), 0);
        }
    }
    if (ctx->key_test_banner) {
        if (ctx->key_test_mode) {
            lv_label_set_text(ctx->key_test_banner, "自由测键中：任意按 KEY0~4 测试 · 再次按 KEY3 退出测键");
            lv_obj_set_style_text_color(ctx->key_test_banner, lv_color_hex(QS_AMBER), 0);
        } else {
            lv_label_set_text(ctx->key_test_banner, "按 KEY3 进入 5 键实测模式 · KEY1/2 正常翻页");
            lv_obj_set_style_text_color(ctx->key_test_banner, lv_color_hex(QS_ACCENT), 0);
        }
    }
    if (ctx->key_test_status) {
        char buf[96];
        if (ctx->last_key_id >= 0 && ctx->last_key_id < 5) {
            snprintf(buf, sizeof(buf), "最近触发: %s  (%d/5)", k_names[ctx->last_key_id], tested);
        } else {
            snprintf(buf, sizeof(buf), "已响应按键: %d / 5", tested);
        }
        lv_label_set_text(ctx->key_test_status, buf);
    }
}

static void update_live_page_data(qs_ctx_t *ctx)
{
    if (ctx->page == 4 && ctx->usb_status_lbl && ctx->usb_status_pill) {
        const char *mname = usb_service_mode_name(usb_service_get_mode());
        bool conn = usb_service_is_configured();
        char buf[64];
        snprintf(buf, sizeof(buf), "当前 USB: %s  (%s)", mname, conn ? "已连接电脑" : "未连接");
        lv_label_set_text(ctx->usb_status_lbl, buf);
        lv_obj_set_style_bg_color(ctx->usb_status_pill,
                                  lv_color_hex(conn ? QS_GREEN_BG : QS_BG_PILL), 0);
        lv_obj_set_style_border_color(ctx->usb_status_pill,
                                      lv_color_hex(conn ? QS_GREEN : QS_BORDER), 0);
        lv_obj_set_style_text_color(ctx->usb_status_lbl,
                                    lv_color_hex(conn ? QS_GREEN : QS_TEXT_PRI), 0);
    }
    if (ctx->page == 5) {
        if (ctx->diag_bat_lbl) {
            bsp_battery_info_t bat;
            char bbuf[48];
            if (bsp_battery_read(&bat) && bat.present) {
                snprintf(bbuf, sizeof(bbuf), "%u.%02u V (%d%%%s)",
                         (unsigned)(bat.voltage_mv / 1000U),
                         (unsigned)((bat.voltage_mv % 1000U) / 10U),
                         bat.percent,
                         bat.charging ? " 充电" : "");
            } else {
                snprintf(bbuf, sizeof(bbuf), "USB 供电中");
            }
            lv_label_set_text(ctx->diag_bat_lbl, bbuf);
        }
        if (ctx->diag_mem_lbl) {
            struct mallinfo mi = mallinfo();
            size_t heap_used_mb = (size_t)mi.uordblks / (1024U * 1024U);
            size_t dma_free_mb = (bsp_dma_pool_total() - bsp_dma_pool_used()) / (1024U * 1024U);
            char mbuf[48];
            snprintf(mbuf, sizeof(mbuf), "Heap用%uM / DMA剩%uM",
                     (unsigned)heap_used_mb, (unsigned)dma_free_mb);
            lv_label_set_text(ctx->diag_mem_lbl, mbuf);
        }
    }
}

static void render_page(qs_ctx_t *ctx)
{
    if (!ctx || !ctx->body) return;

    ctx->key_test_mode = false;
    ctx->key_test_banner = NULL;
    ctx->key_test_status = NULL;
    for (int i = 0; i < 5; i++) ctx->key_badges[i] = NULL;
    ctx->usb_status_lbl = NULL;
    ctx->usb_status_pill = NULL;
    ctx->diag_bat_lbl = NULL;
    ctx->diag_mem_lbl = NULL;
    ctx->btn_start = NULL;
    ctx->btn_replay = NULL;

    lv_obj_clean(ctx->body);

    /* Update header step & progress capsules */
    char step_buf[24];
    snprintf(step_buf, sizeof(step_buf), "%d / %d", ctx->page + 1, QS_PAGE_COUNT);
    lv_label_set_text(ctx->hdr_step, step_buf);
    for (int i = 0; i < QS_PAGE_COUNT; i++) {
        uint32_t c = (i == ctx->page) ? QS_ACCENT : (i < ctx->page ? 0x1E6C93U : 0x1E293BU);
        lv_obj_set_style_bg_color(ctx->prog_bars[i], lv_color_hex(c), 0);
    }

    const int sc = (ctx->sc > 0) ? ctx->sc : 1;
    const int pad_x = (sc > 1) ? 36 : 16;
    const int cw = ((ctx->scr_w > 0U) ? (int)ctx->scr_w : 360) - pad_x * 2;
    syscfg_data_t *cfg = vfs_get_syscfg();

    switch (ctx->page) {
    case 0: {
        /* Page 1: Welcome + Live Hardware Identity */
        lv_obj_t *hero = make_card(ctx->body, cw, 16, 16, QS_ACCENT_DIM, QS_ACCENT);
        add_lbl(hero, "WELCOME // RHODES ISLAND", qs_font_body(12), QS_ACCENT, cw - 32 * sc);
        add_lbl(hero, "欢迎使用 ArkEPass RTOS", qs_font_title(22), QS_TEXT_PRI, cw - 32 * sc);
        add_lbl(hero, "全新 FreeRTOS 实时内核 · 60fps 硬件视频解码 · RTOS 玻璃态交互界面",
                qs_font_body(14), 0xCBD5E1U, cw - 32 * sc);

        lv_obj_t *hw = make_card(ctx->body, cw, 14, 12, QS_BG_CARD, QS_BORDER);
        add_lbl(hw, "本机硬件识别", qs_font_title(15), QS_ACCENT, cw - 28 * sc);
        const plat_soc_info_t *soc = plat_soc_get_info();
        const char *soc_short = (soc && soc->soc_id == EPASS_SOC_SUNIV_F1C100S) ? "F1C100s" : "F1C200s";
        unsigned dram_mb = (soc && soc->dram_mib >= 32U) ? (unsigned)soc->dram_mib : 64U;
        char rev_s[40], scr_s[40], sto_s[48];
        uint32_t sw = DISP_SAFE_WIDTH, sh = DISP_SAFE_HEIGHT;
        bsp_disp_get_safe_size(&sw, &sh);
        snprintf(rev_s, sizeof(rev_s), "%s (%uM) Rev %s",
                 soc_short, dram_mb,
                 syscfg_board_rev_name(cfg ? cfg->board_rev : EPASS_BOARD_REV_0_6));
        snprintf(scr_s, sizeof(scr_s), "%s (%lux%lu)",
                 syscfg_screen_name(cfg ? cfg->screen_type : EPASS_SCREEN_LAOWU),
                 (unsigned long)sw, (unsigned long)sh);
        vfs_status_t vst;
        vfs_storage_get_status(&vst);
        if (vst.sd_mounted && vst.sd_total_kib > 0U) {
            char sz[28];
            vfs_format_kib_pair(vst.sd_free_kib, vst.sd_total_kib, sz, sizeof(sz));
            snprintf(sto_s, sizeof(sto_s), "TF卡 (%s)", sz);
        } else if (vst.nand_mounted) {
            char sz[28];
            vfs_format_kib_pair(vst.nand_free_kib, vst.nand_total_kib, sz, sizeof(sz));
            snprintf(sto_s, sizeof(sto_s), "SPI-NAND (%s)", sz);
        } else {
            snprintf(sto_s, sizeof(sto_s), "内置只读模式");
        }
        add_kv_row(hw, "主板平台", rev_s, QS_TEXT_PRI);
        add_kv_row(hw, "显示驱动", scr_s, QS_TEXT_PRI);
        add_kv_row(hw, "数据存储", sto_s, QS_GREEN);
        add_kv_row(hw, "系统架构", "FreeRTOS 11.3 · LVGL 9.6", QS_TEXT_PRI);

        lv_obj_t *tip = make_card(ctx->body, cw, 14, 12, QS_BG_CARD_ALT, QS_BORDER);
        add_lbl(tip, ctx->first_boot
                ? "首次开机自动进入新手引导，约 1 分钟即可掌握全部操作。随时可按 KEY4 跳过，日后可在「应用 > 快速上手」重温。"
                : "随时可按 KEY1 / KEY2 翻阅全部 7 页指南，按 KEY4 返回应用列表。",
                qs_font_body(13), QS_TEXT_SEC, cw - 28 * sc);
        break;
    }

    case 1: {
        /* Page 2: Interactive 5-Key Test */
        add_lbl(ctx->body, "五键布局与实时手感测试", qs_font_title(20), QS_TEXT_PRI, cw);
        ctx->key_test_banner = add_lbl(ctx->body, "", qs_font_body(13), QS_ACCENT, cw);

        static const char *const labels[5] = {
            "KEY0  电源键（长按弹窗）",
            "KEY1  左 / 上（切换上项）",
            "KEY2  右 / 下（切换下项）",
            "KEY3  确认 / 主菜单",
            "KEY4  返回 / 退出",
        };
        for (int i = 0; i < 5; i++) {
            lv_obj_t *row = lv_obj_create(ctx->body);
            lv_obj_remove_style_all(row);
            lv_obj_set_size(row, cw, 54 * sc);
            lv_obj_set_style_bg_color(row, lv_color_hex(QS_BG_CARD), 0);
            lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
            lv_obj_set_style_border_color(row, lv_color_hex(QS_BORDER), 0);
            lv_obj_set_style_border_width(row, sc, 0);
            lv_obj_set_style_radius(row, 10 * sc, 0);
            lv_obj_set_style_pad_hor(row, 12 * sc, 0);
            lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
            lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            lv_obj_set_scrollable(row, false);

            (void)add_lbl(row, labels[i], qs_font_body(14), QS_TEXT_PRI, cw - 78 * sc);
            (void)add_lbl(row, "--", qs_font_title(15), QS_TEXT_MUTED, 0);
            ctx->key_badges[i] = row;
        }
        ctx->key_test_status = add_lbl(ctx->body, "", qs_font_body(13), QS_TEXT_SEC, cw);
        update_key_test_visuals(ctx);
        break;
    }

    case 2: {
        /* Page 3: Operator Playback & Next Glass UI */
        add_lbl(ctx->body, "干员展示与 RTOS 界面", qs_font_title(20), QS_TEXT_PRI, cw);

        lv_obj_t *c1 = make_card(ctx->body, cw, 14, 12, QS_BG_CARD, QS_BORDER);
        add_lbl(c1, "1. 快速切换干员", qs_font_title(16), QS_ACCENT, cw - 28 * sc);
        add_lbl(c1, "在主播放画面下，按 KEY1 或 KEY2 直接打开干员列表，选择目标后按 KEY3 即可带过场动画切换，按 KEY4 直接回到播放态。",
                qs_font_body(14), QS_TEXT_SEC, cw - 28 * sc);

        lv_obj_t *c2 = make_card(ctx->body, cw, 14, 12, QS_BG_CARD, QS_BORDER);
        add_lbl(c2, "2. RTOS 暗黑玻璃主菜单", qs_font_title(16), QS_ACCENT, cw - 28 * sc);
        add_lbl(c2, "主画面按 KEY3 进入主菜单，可快速访问干员列表、文件管理、内置应用、设备信息与系统设置。浏览菜单时背景视频保持 60fps 流畅播放。",
                qs_font_body(14), QS_TEXT_SEC, cw - 28 * sc);

        lv_obj_t *c3 = make_card(ctx->body, cw, 14, 12, QS_BG_CARD_ALT, QS_BORDER);
        add_lbl(c3, "3. 新版动态叠加层与无素材待机", qs_font_title(16), QS_AMBER, cw - 28 * sc);
        add_lbl(c3, "原生支持 RTOS 32位全彩光束叠加层与 v1/v2/v3 素材配置；尚未导入干员时自动展示 RTOS 待机画面。",
                qs_font_body(14), QS_TEXT_SEC, cw - 28 * sc);
        break;
    }

    case 3: {
        /* Page 4: Power & Shutdown Dialog */
        add_lbl(ctx->body, "电源键与安全开关机", qs_font_title(20), QS_TEXT_PRI, cw);

        lv_obj_t *c1 = make_card(ctx->body, cw, 14, 14, QS_BG_CARD, QS_BORDER);
        add_lbl(c1, "短按 KEY0  ·  取消电源弹窗", qs_font_title(16), QS_ACCENT, cw - 28 * sc);
        add_lbl(c1, "为防止日常误触，菜单界面短按电源键不再直接跳转主屏；仅在电源弹窗打开时短按可快速取消。",
                qs_font_body(14), QS_TEXT_SEC, cw - 28 * sc);

        lv_obj_t *c2 = make_card(ctx->body, cw, 14, 14, QS_ACCENT_DIM, QS_ACCENT);
        add_lbl(c2, "长按 KEY0 (0.8秒)  ·  =电源操作=", qs_font_title(16), QS_TEXT_PRI, cw - 28 * sc);
        add_lbl(c2, "弹出 RTOS 三选一操作面板：\n  • 取消 — 返回当前画面\n  • 重启设备 — 同步存储后软重启\n  • 关闭电源 — 同步存储并硬件断电",
                qs_font_body(14), 0xE2E8F0U, cw - 28 * sc);

        lv_obj_t *c3 = make_card(ctx->body, cw, 14, 12, QS_BG_CARD_ALT, QS_BORDER);
        add_lbl(c3, "数据安全保护", qs_font_title(15), QS_GREEN, cw - 28 * sc);
        add_lbl(c3, "所有重启与关机路径均自动刷新 SPI-NAND DHARA 日志落盘，防止刚导入的干员素材丢失。",
                qs_font_body(13), QS_TEXT_SEC, cw - 28 * sc);
        break;
    }

    case 4: {
        /* Page 5: PC Connection & Importing Assets */
        add_lbl(ctx->body, "连接电脑与导入干员素材", qs_font_title(20), QS_TEXT_PRI, cw);

        ctx->usb_status_pill = make_card(ctx->body, cw, 14, 10, QS_BG_PILL, QS_BORDER);
        ctx->usb_status_lbl = add_lbl(ctx->usb_status_pill, "正在检测 USB 状态...", qs_font_body(14), QS_TEXT_PRI, cw - 28 * sc);

        lv_obj_t *c1 = make_card(ctx->body, cw, 14, 12, QS_ACCENT_DIM, QS_ACCENT);
        add_lbl(c1, "方式一：EP设备管理器（推荐）", qs_font_title(15), QS_ACCENT, cw - 28 * sc);
        {
            const int qr_sz = 92 * sc;
            const int qr_pad = 5 * sc;
            const int qr_box_sz = qr_sz + qr_pad * 2;
            const int col_gap = 10 * sc;
            int left_w = (cw - 28 * sc) - qr_box_sz - col_gap;
            if (left_w < 120 * sc) left_w = 120 * sc;

            lv_obj_t *row = lv_obj_create(c1);
            lv_obj_remove_style_all(row);
            lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
            lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
            lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            lv_obj_set_style_pad_column(row, col_gap, 0);
            lv_obj_set_scrollable(row, false);

            add_lbl(row,
                    "扫码下载桌面工具箱或 Android App。USB 选 EPASS 即插即用，支持云端干员/应用商店、自动校时与 OTA（兼容 epm）。",
                    qs_font_body(13), 0xE2E8F0U, left_w);

            lv_obj_t *qr_box = lv_obj_create(row);
            lv_obj_remove_style_all(qr_box);
            lv_obj_set_size(qr_box, qr_box_sz, qr_box_sz);
            lv_obj_set_style_bg_color(qr_box, lv_color_white(), 0);
            lv_obj_set_style_bg_opa(qr_box, LV_OPA_COVER, 0);
            lv_obj_set_style_radius(qr_box, 6 * sc, 0);
            lv_obj_set_style_pad_all(qr_box, qr_pad, 0);
            lv_obj_set_scrollable(qr_box, false);

            lv_obj_t *qr = lv_qrcode_create(qr_box);
            lv_qrcode_set_size(qr, qr_sz);
            lv_qrcode_set_dark_color(qr, lv_color_black());
            lv_qrcode_set_light_color(qr, lv_color_white());
            lv_qrcode_update(qr, QS_DOWNLOAD_URL, (uint32_t)strlen(QS_DOWNLOAD_URL));
            lv_obj_center(qr);
        }

        lv_obj_t *c2 = make_card(ctx->body, cw, 14, 12, QS_BG_CARD, QS_BORDER);
        add_lbl(c2, "方式二：MTP 媒体传输 / 兼容说明", qs_font_title(15), QS_AMBER, cw - 28 * sc);
        add_lbl(c2, "切换 USB 模式为 MTP 可像 U 盘一样把干员文件夹拷入 assets/ 目录。兼容 v1/v2/v3 epconfig.json 及 360p / 720p H.264 视频。",
                qs_font_body(13), QS_TEXT_SEC, cw - 28 * sc);

        update_live_page_data(ctx);
        break;
    }

    case 5: {
        /* Page 6: Built-in Apps & Live Hardware Self-Test */
        add_lbl(ctx->body, "内置应用与本机实时自检", qs_font_title(20), QS_TEXT_PRI, cw);

        lv_obj_t *diag = make_card(ctx->body, cw, 14, 12, QS_BG_CARD, QS_BORDER);
        add_lbl(diag, "硬件状态自检", qs_font_title(15), QS_GREEN, cw - 28 * sc);

        vfs_status_t vst;
        vfs_storage_get_status(&vst);
        char nand_s[48], op_s[32];
        if (vst.sd_mounted && vst.sd_total_kib > 0U) {
            char sz[28];
            vfs_format_kib_pair(vst.sd_free_kib, vst.sd_total_kib, sz, sizeof(sz));
            snprintf(nand_s, sizeof(nand_s), "TF 可用 %s", sz);
        } else if (vst.nand_mounted) {
            char sz[28];
            vfs_format_kib_pair(vst.nand_free_kib, vst.nand_total_kib, sz, sizeof(sz));
            snprintf(nand_s, sizeof(nand_s), "可用 %s", sz);
        } else {
            snprintf(nand_s, sizeof(nand_s), "未挂载");
        }
        snprintf(op_s, sizeof(op_s), "%d 位已载入", g_prts.operator_count);

        add_kv_row(diag, "SPI-NAND", nand_s, vst.nand_mounted ? QS_GREEN : QS_AMBER);
        {
            char bb_s[40];
            const spinand_info_t *ni = bsp_spinand_get_info();
            int bad_cnt = bsp_spinand_get_bad_block_count();
            uint32_t bb_col = QS_GREEN;
            if (bad_cnt >= 0 && ni && ni->num_blocks > 0U) {
                snprintf(bb_s, sizeof(bb_s), "%d / %lu 块%s",
                         bad_cnt, (unsigned long)ni->num_blocks,
                         bad_cnt == 0 ? " (健康)" : "");
                if (bad_cnt > 20) bb_col = QS_AMBER;
            } else {
                snprintf(bb_s, sizeof(bb_s), "未检测到");
                bb_col = QS_TEXT_MUTED;
            }
            add_kv_row(diag, "Flash 坏块", bb_s, bb_col);
        }
        {
            lv_obj_t *r = lv_obj_create(diag);
            lv_obj_remove_style_all(r);
            lv_obj_set_size(r, LV_PCT(100), LV_SIZE_CONTENT);
            lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
            lv_obj_set_flex_align(r, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            add_lbl(r, "运行内存", qs_font_body(14), QS_TEXT_SEC, 0);
            ctx->diag_mem_lbl = add_lbl(r, "--", qs_font_body(14), QS_TEXT_PRI, 0);
        }
        {
            lv_obj_t *r = lv_obj_create(diag);
            lv_obj_remove_style_all(r);
            lv_obj_set_size(r, LV_PCT(100), LV_SIZE_CONTENT);
            lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
            lv_obj_set_flex_align(r, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            add_lbl(r, "电池电压", qs_font_body(14), QS_TEXT_SEC, 0);
            ctx->diag_bat_lbl = add_lbl(r, "--", qs_font_body(14), QS_AMBER, 0);
        }
        add_kv_row(diag, "视频硬解", "Cedrus VE 就绪", QS_GREEN);
        add_kv_row(diag, "当前干员", op_s, QS_ACCENT);

        lv_obj_t *apps = make_card(ctx->body, cw, 14, 12, QS_BG_CARD_ALT, QS_BORDER);
        add_lbl(apps, "预置工具与扩展生态", qs_font_title(15), QS_ACCENT, cw - 28 * sc);
        add_lbl(apps, "• 图片查看 / 视频播放 / 电子书 (UTF-8 & GBK)\n• 文件管理 / 系统维护 / 维护终端 (Shell)\n• 内置 MicroPython 引擎，支持自定义脚本应用",
                qs_font_body(13), QS_TEXT_SEC, cw - 28 * sc);

        update_live_page_data(ctx);
        break;
    }

    case 6:
    default: {
        /* Page 7: Complete & Launch Pass */
        lv_obj_t *done = make_card(ctx->body, cw, 16, 18, QS_GREEN_BG, QS_GREEN);
        add_lbl(done, "SETUP COMPLETE // READY", qs_font_body(12), QS_GREEN, cw - 32 * sc);
        add_lbl(done, "一切准备就绪！", qs_font_title(24), QS_TEXT_PRI, cw - 32 * sc);
        add_lbl(done, "现在即可进入通行证主画面。日后如需再次查看教程，打开「主菜单 > 应用 > 快速上手」即可；恢复出厂设置后也会自动再次引导。",
                qs_font_body(14), 0xCBD5E1U, cw - 32 * sc);

        ctx->finish_focus = 0;

        ctx->btn_start = lv_obj_create(ctx->body);
        lv_obj_remove_style_all(ctx->btn_start);
        lv_obj_set_size(ctx->btn_start, cw, 56 * sc);
        lv_obj_set_style_bg_opa(ctx->btn_start, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(ctx->btn_start, 12 * sc, 0);
        lv_obj_set_flex_flow(ctx->btn_start, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(ctx->btn_start, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        add_lbl(ctx->btn_start, "开始使用通行证", qs_font_title(18), 0x06101AU, 0);

        ctx->btn_replay = lv_obj_create(ctx->body);
        lv_obj_remove_style_all(ctx->btn_replay);
        lv_obj_set_size(ctx->btn_replay, cw, 48 * sc);
        lv_obj_set_style_bg_opa(ctx->btn_replay, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(ctx->btn_replay, 12 * sc, 0);
        lv_obj_set_flex_flow(ctx->btn_replay, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(ctx->btn_replay, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        add_lbl(ctx->btn_replay, "从头再看一遍", qs_font_body(15), QS_TEXT_SEC, 0);

        update_finish_buttons(ctx);
        break;
    }
    }

    /* Footer key hint */
    if (ctx->page == 6) {
        lv_label_set_text(ctx->footer_lbl, "KEY1/2 选择   ·   KEY3 确认   ·   KEY4 返回上页");
    } else if (ctx->page == 1) {
        lv_label_set_text(ctx->footer_lbl, "KEY1/2 翻页   ·   KEY3 测键模式   ·   KEY4 跳过");
    } else if (ctx->page == 0) {
        lv_label_set_text(ctx->footer_lbl, "KEY2 下一页   ·   KEY3 下一页   ·   KEY4 跳过");
    } else {
        lv_label_set_text(ctx->footer_lbl, "KEY1 上页   ·   KEY2/3 下页   ·   KEY4 跳过");
    }
}

static void handle_key_event(qs_ctx_t *ctx, hal_key_t k)
{
    /* In interactive key-test mode on Page 2, capture all keys without leaving */
    if (ctx->page == 1 && ctx->key_test_mode) {
        int kid = -1;
        if (k == HAL_KEY_1) kid = 1;
        else if (k == HAL_KEY_2) kid = 2;
        else if (k == HAL_KEY_3) kid = 3;
        else if (k == HAL_KEY_4) kid = 4;
        if (kid >= 0) {
            ctx->tested_mask |= (uint8_t)(1U << kid);
            ctx->last_key_id = kid;
        }
        /* Pressing KEY3 exits interactive test mode cleanly */
        if (k == HAL_KEY_3) {
            ctx->key_test_mode = false;
            lv_label_set_text(ctx->footer_lbl, "KEY1/2 翻页   ·   KEY3 测键模式   ·   KEY4 跳过");
        }
        update_key_test_visuals(ctx);
        return;
    }

    if (ctx->page == 6) {
        if (k == HAL_KEY_1 || k == HAL_KEY_2) {
            ctx->finish_focus = (ctx->finish_focus == 0) ? 1 : 0;
            update_finish_buttons(ctx);
            return;
        }
        if (k == HAL_KEY_3) {
            if (ctx->finish_focus == 0) {
                qs_mark_onboarding_done(ctx);
                ctx->running = false;
            } else {
                ctx->page = 0;
                render_page(ctx);
            }
            return;
        }
        if (k == HAL_KEY_4) {
            ctx->page = 5;
            render_page(ctx);
            return;
        }
        return;
    }

    switch (k) {
    case HAL_KEY_1:
        if (ctx->page > 0) {
            ctx->page--;
            render_page(ctx);
        }
        break;
    case HAL_KEY_2:
        if (ctx->page + 1 < QS_PAGE_COUNT) {
            ctx->page++;
            render_page(ctx);
        }
        break;
    case HAL_KEY_3:
        if (ctx->page == 1) {
            ctx->key_test_mode = true;
            ctx->tested_mask |= (uint8_t)(1U << 3);
            ctx->last_key_id = 3;
            lv_label_set_text(ctx->footer_lbl, "测键中: 任意按 KEY0~4 · 按 KEY3 退出测键");
            update_key_test_visuals(ctx);
        } else if (ctx->page + 1 < QS_PAGE_COUNT) {
            ctx->page++;
            render_page(ctx);
        }
        break;
    case HAL_KEY_4:
        qs_mark_onboarding_done(ctx);
        ctx->running = false;
        break;
    default:
        break;
    }
}

int app_quick_start_main(void)
{
    qs_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.page = 0;
    ctx.first_boot = s_next_launch_first_boot;
    s_next_launch_first_boot = false;
    ctx.running = true;
    ctx.last_key_id = -1;
    ctx.prev_raw_key = EPASS_KEY_NONE;

    hal_input_t input;
    (void)hal_input_init(&input);

    /* Ensure Layer 2 UI plane is visible on screen */
    bsp_disp_layer_enable(2, true);
    bsp_disp_commit();

    ctx.scr_w = DISP_SAFE_WIDTH;
    ctx.scr_h = DISP_SAFE_HEIGHT;
    bsp_disp_get_safe_size(&ctx.scr_w, &ctx.scr_h);
    ctx.sc = (ctx.scr_w >= 640U) ? 2 : 1;
    s_qs_scale = ctx.sc;
    const int sc = ctx.sc;
    const int W = (int)ctx.scr_w;
    const int H = (int)ctx.scr_h;
    const int pad_x = (sc > 1) ? 36 : 16;
    const int cw = W - pad_x * 2;
    const int hdr_h = 62 * sc;
    const int ftr_h = 54 * sc;
    const int body_y = hdr_h + 6 * sc;
    const int body_h = H - body_y - ftr_h - 2 * sc;

    lv_obj_t *scr = lv_screen_active();
    lv_obj_remove_style_all(scr);
    lv_obj_set_style_bg_color(scr, lv_color_hex(QS_BG_MAIN), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(scr, false);

    ctx.root = lv_obj_create(scr);
    lv_obj_remove_style_all(ctx.root);
    lv_obj_set_size(ctx.root, W, H);
    lv_obj_set_style_bg_color(ctx.root, lv_color_hex(QS_BG_MAIN), 0);
    lv_obj_set_style_bg_opa(ctx.root, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(ctx.root, false);

    /* Top Header */
    lv_obj_t *hdr = lv_obj_create(ctx.root);
    lv_obj_remove_style_all(hdr);
    lv_obj_set_pos(hdr, 0, 0);
    lv_obj_set_size(hdr, W, hdr_h);
    lv_obj_set_style_bg_color(hdr, lv_color_hex(0x0E1622U), 0);
    lv_obj_set_style_bg_opa(hdr, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(hdr, lv_color_hex(QS_BORDER), 0);
    lv_obj_set_style_border_width(hdr, sc, 0);
    lv_obj_set_style_border_side(hdr, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_scrollable(hdr, false);

    ctx.hdr_badge = add_lbl(hdr, ctx.first_boot ? "新手教程 · QUICK START" : "快速上手 · QUICK START",
                            qs_font_title(15), QS_ACCENT, 0);
    lv_obj_set_pos(ctx.hdr_badge, pad_x, 12 * sc);

    ctx.hdr_step = add_lbl(hdr, "1 / 7", qs_font_title(15), QS_TEXT_PRI, 0);
    lv_obj_align(ctx.hdr_step, LV_ALIGN_TOP_RIGHT, -pad_x, 12 * sc);

    /* 7-segment progress capsule bar */
    lv_obj_t *pbar = lv_obj_create(hdr);
    lv_obj_remove_style_all(pbar);
    lv_obj_set_pos(pbar, pad_x, 44 * sc);
    lv_obj_set_size(pbar, cw, 6 * sc);
    lv_obj_set_flex_flow(pbar, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(pbar, 4 * sc, 0);
    lv_obj_set_scrollable(pbar, false);
    const int seg_w = (cw - (QS_PAGE_COUNT - 1) * 4 * sc) / QS_PAGE_COUNT;
    for (int i = 0; i < QS_PAGE_COUNT; i++) {
        lv_obj_t *seg = lv_obj_create(pbar);
        lv_obj_remove_style_all(seg);
        lv_obj_set_size(seg, seg_w, 5 * sc);
        lv_obj_set_style_radius(seg, 3 * sc, 0);
        lv_obj_set_style_bg_opa(seg, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(seg, lv_color_hex(0x1E293BU), 0);
        ctx.prog_bars[i] = seg;
    }

    /* Main Content Container */
    ctx.body = lv_obj_create(ctx.root);
    lv_obj_remove_style_all(ctx.body);
    lv_obj_set_pos(ctx.body, 0, body_y);
    lv_obj_set_size(ctx.body, W, body_h);
    lv_obj_set_style_pad_hor(ctx.body, pad_x, 0);
    lv_obj_set_style_pad_ver(ctx.body, 8 * sc, 0);
    lv_obj_set_style_pad_row(ctx.body, 8 * sc, 0);
    lv_obj_set_flex_flow(ctx.body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollable(ctx.body, true);
    lv_obj_set_scrollbar_mode(ctx.body, LV_SCROLLBAR_MODE_AUTO);

    /* Bottom Footer Hint Bar */
    lv_obj_t *ftr = lv_obj_create(ctx.root);
    lv_obj_remove_style_all(ftr);
    lv_obj_set_pos(ftr, 0, H - ftr_h);
    lv_obj_set_size(ftr, W, ftr_h);
    lv_obj_set_style_bg_color(ftr, lv_color_hex(0x0E1622U), 0);
    lv_obj_set_style_bg_opa(ftr, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(ftr, lv_color_hex(QS_BORDER), 0);
    lv_obj_set_style_border_width(ftr, sc, 0);
    lv_obj_set_style_border_side(ftr, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_flex_flow(ftr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(ftr, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(ftr, false);

    ctx.footer_lbl = add_lbl(ftr, "", qs_font_body(13), QS_TEXT_SEC, 0);

    render_page(&ctx);
    lv_timer_handler();

    syscfg_data_t *cfg = vfs_get_syscfg();
    uint32_t rev = cfg ? cfg->board_rev : EPASS_BOARD_REV_0_6;

    while (ctx.running && !hal_freertos_stop_requested()) {
        /* On Page 2 in key_test_mode, directly catch raw KEY0 (power button; intentionally ignored by hal_input) */
        if (ctx.page == 1 && ctx.key_test_mode) {
            epass_key_t raw = bsp_lradc_poll_key(rev);
            if (raw == EPASS_KEY_0 && ctx.prev_raw_key != EPASS_KEY_0) {
                ctx.tested_mask |= (uint8_t)(1U << 0);
                ctx.last_key_id = 0;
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
