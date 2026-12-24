/*
 * ArkEPass FreeRTOS Next — Rewritten "系统维护" (System Maintenance)
 *
 * Pure vector LVGL 9.6 Sable Ops Next-styled maintenance suite featuring:
 *  1. Arch-firmware-style Hardware Revision & Screen Driver Switcher
 *     (board_rev v0.2/0.3/0.5/0.6, screen laowu/hsd/boe/boe_035/hsd_nv3052/hg4274,
 *      live swap_br preview, boot_style, Save & Reboot / Save Only)
 *  2. System & Storage Overview (syscfg A/B, NAND/TF, Heap/DMA, Battery, PRTS)
 *  3. Storage Sync & PRTS Rescan (DHARA FTL checkpoint + catalog refresh)
 *  4. Re-arm First-Boot Onboarding Tutorial (onboarding_done = 0)
 *  5. Format TF Card (FatFs f_mkfs on 0:/ with safety confirmation)
 *  6. Factory Reset (syscfg defaults + safe reboot; preserves user assets)
 *  7. Safe Reboot (DHARA sync + WDT reset)
 */

#include <malloc.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

#include "lvgl.h"
#include "bsp_ccu.h"
#include "bsp_disp.h"
#include "bsp_dma_pool.h"
#include "bsp_lradc.h"
#include "bsp_mmc.h"
#include "bsp_spinand.h"
#include "bsp_timer.h"
#include "ff.h"
#include "hal_input.h"
#include "ota_updater.h"
#include "plat_soc.h"
#include "prts/prts.h"
#include "syscfg.h"
#include "ui/font_registry.h"
#include "vfs_storage.h"

#ifndef EPASS_BIGSCREEN_LITE
extern prts_t g_prts;
#endif
extern bool hal_freertos_stop_requested(void);
extern int ui_host_reload_catalog(bool use_sd);

/* Sable Ops Next palette (consistent with quick_start_next.c) */
#define SM_BG_MAIN      0x0B1018U
#define SM_BG_HDR       0x0E1622U
#define SM_BG_CARD      0x141E2DU
#define SM_BG_CARD_ALT  0x1A2638U
#define SM_BG_SEL       0x15354EU
#define SM_BORDER       0x2A3B52U
#define SM_ACCENT       0x29B6F6U
#define SM_AMBER        0xFFB74DU
#define SM_GREEN        0x66BB6AU
#define SM_GREEN_BG     0x153620U
#define SM_RED          0xEF5350U
#define SM_RED_BG       0x3B1618U
#define SM_TEXT_PRI     0xF1F5F9U
#define SM_TEXT_SEC     0x94A3B8U
#define SM_TEXT_MUTED   0x64748BU

typedef enum {
    SM_VIEW_MENU = 0,
    SM_VIEW_HW_SCREEN,
    SM_VIEW_OTA,
    SM_VIEW_OTA_PROGRESS,
    SM_VIEW_SYSINFO,
    SM_VIEW_CONFIRM,
    SM_VIEW_MESSAGE,
} sm_view_t;

typedef enum {
    SM_ACT_NONE = 0,
    SM_ACT_FORMAT_TF,
    SM_ACT_FACTORY_RESET,
    SM_ACT_REBOOT,
    SM_ACT_OTA_ROLLBACK,
} sm_confirm_act_t;

#define SM_MENU_COUNT   8
#define SM_HW_ROW_COUNT 5
#define SM_OTA_ROW_COUNT 3

typedef struct {
    bool      running;
    sm_view_t view;
    int       menu_idx;
    int       hw_idx;
    int       ota_idx;
    int       confirm_focus; /* 0 = Cancel (safe default), 1 = Confirm */
    sm_confirm_act_t confirm_act;

    /* Draft hardware & screen settings (Arch firstboot-select style) */
    uint32_t  draft_rev;
    uint32_t  draft_screen;
    uint32_t  draft_swap_br;
    bool      orig_swap_br;

    /* Discovered OTA package */
    bool             ota_pkg_found;
    char             ota_pkg_path[128];
    ota_image_info_t ota_pkg_info;
    char             ota_pkg_err[96];

    /* Message view payload */
    char      msg_title[64];
    char      msg_body[224];
    uint32_t  msg_accent;
    uint32_t  msg_bg;
    sm_view_t msg_ret_view;

    lv_obj_t *root;
    lv_obj_t *hdr_title;
    lv_obj_t *hdr_badge;
    lv_obj_t *body;
    lv_obj_t *footer_lbl;

    lv_obj_t *menu_rows[SM_MENU_COUNT];
    lv_obj_t *hw_rows[SM_HW_ROW_COUNT];
    lv_obj_t *hw_vals[3];
    lv_obj_t *hw_note;
    lv_obj_t *ota_rows[SM_OTA_ROW_COUNT];
    lv_obj_t *ota_prog_bar;
    lv_obj_t *ota_prog_pct;
    lv_obj_t *ota_prog_stg;
    lv_obj_t *btn_cancel;
    lv_obj_t *btn_ok;

    uint32_t  scr_w;
    uint32_t  scr_h;
    int       sc;
    int       ota_prog_max_w;
} sm_ctx_t;

static int s_sm_scale = 1;

static const lv_font_t *sm_ftitle(int sz)
{
    const lv_font_t *f = font_get(FONT_TITLE, sz * s_sm_scale);
    return f ? f : lv_font_get_default();
}

static const lv_font_t *sm_fbody(int sz)
{
    const lv_font_t *f = font_get(FONT_BODY, sz * s_sm_scale);
    return f ? f : lv_font_get_default();
}

static const char *screen_label_pretty(uint32_t scr)
{
    switch (scr) {
    case EPASS_SCREEN_LAOWU:      return "laowu (ST7701)";
    case EPASS_SCREEN_HSD:        return "hsd (ST7701)";
    case EPASS_SCREEN_BOE:        return "boe (ST7701)";
    case EPASS_SCREEN_BOE_035:    return "boe_035 (720p)";
    case EPASS_SCREEN_HSD_NV3052: return "hsd_nv3052 (720p)";
    case EPASS_SCREEN_HG4274:        return "hg4274 (G6 倒装)";
    case EPASS_SCREEN_LCD10_SSD2828: return "lcd10 (B0.1 10\" 800x1280)";
    default:                         return "unknown";
    }
}

static const char *rev_hw_note(uint32_t rev)
{
    switch (rev) {
    case EPASS_BOARD_REV_0_2: return "Rev 0.2: 屏 CS=PE3 · 早期分压按键";
    case EPASS_BOARD_REV_0_3: return "Rev 0.3: 屏 CS=PE3 · 早期分压按键";
    case EPASS_BOARD_REV_0_5: return "Rev 0.5: 屏 CS=PE11 · 5键 LRADC";
    case EPASS_BOARD_REV_0_6:  return "Rev 0.6: 屏 CS=PE11 · 5键 LRADC · PE2断电";
    case EPASS_BOARD_REV_B0_1: return "B0.1 保资10寸价签: SSD2828 · PA1电量 · 无按键(RNDIS遥控)";
    default:                   return "未知主板版本";
    }
}

static const char *screen_hw_note(uint32_t scr)
{
    switch (scr) {
    case EPASS_SCREEN_LAOWU:      return "laowu: 384x640 ST7701 · 24MHz (v0.6 常用)";
    case EPASS_SCREEN_HSD:        return "hsd: 384x640 ST7701 · 24MHz";
    case EPASS_SCREEN_BOE:        return "boe: 384x640 ST7701 · 24MHz";
    case EPASS_SCREEN_BOE_035:    return "boe_035: 720x1280 高分屏 · 60MHz";
    case EPASS_SCREEN_HSD_NV3052: return "hsd_nv3052: 720x1280 高分屏 · 40MHz";
    case EPASS_SCREEN_HG4274:        return "hg4274 G6: 360x640 · 21MHz · 倒装翻转+G6 Gamma";
    case EPASS_SCREEN_LCD10_SSD2828: return "lcd10: 800x1280 SSD2828 MIPI桥 · 76MHz · PD19 DE";
    default:                         return "未知屏幕驱动";
    }
}

static lv_obj_t *make_card(lv_obj_t *parent, int w, int px, int py, uint32_t bg, uint32_t border)
{
    lv_obj_t *c = lv_obj_create(parent);
    lv_obj_remove_style_all(c);
    lv_obj_set_size(c, w, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(c, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(c, lv_color_hex(border), 0);
    lv_obj_set_style_border_width(c, s_sm_scale, 0);
    lv_obj_set_style_radius(c, 12 * s_sm_scale, 0);
    lv_obj_set_style_pad_hor(c, px * s_sm_scale, 0);
    lv_obj_set_style_pad_ver(c, py * s_sm_scale, 0);
    lv_obj_set_style_pad_row(c, 6 * s_sm_scale, 0);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
    lv_obj_clear_flag(c, LV_OBJ_FLAG_SCROLLABLE);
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
    add_lbl(row, k, sm_fbody(13), SM_TEXT_SEC, 0);
    add_lbl(row, v, sm_fbody(13), vcolor, 0);
}

static void style_row_sel(lv_obj_t *row, bool selected, uint32_t normal_bg, uint32_t sel_bg, uint32_t sel_bd)
{
    if (!row) return;
    lv_obj_set_style_bg_color(row, lv_color_hex(selected ? sel_bg : normal_bg), 0);
    lv_obj_set_style_border_color(row, lv_color_hex(selected ? sel_bd : SM_BORDER), 0);
    lv_obj_set_style_border_width(row, (selected ? 2 : 1) * s_sm_scale, 0);
}

static void refresh_menu_focus(sm_ctx_t *ctx)
{
    for (int i = 0; i < SM_MENU_COUNT; i++) {
        bool danger = (i >= 6);
        style_row_sel(ctx->menu_rows[i], i == ctx->menu_idx,
                      SM_BG_CARD,
                      danger ? SM_RED_BG : SM_BG_SEL,
                      danger ? SM_AMBER : SM_ACCENT);
    }
}

static void refresh_ota_focus(sm_ctx_t *ctx)
{
    for (int i = 0; i < SM_OTA_ROW_COUNT; i++) {
        bool sel = (i == ctx->ota_idx);
        if (i == 0) {
            style_row_sel(ctx->ota_rows[i], sel, 0x123850U, SM_ACCENT, 0x81D4FAU);
            lv_obj_t *l = lv_obj_get_child(ctx->ota_rows[i], 0);
            if (l) lv_obj_set_style_text_color(l, lv_color_hex(sel ? 0x06101AU : SM_TEXT_PRI), 0);
        } else {
            style_row_sel(ctx->ota_rows[i], sel, SM_BG_CARD, SM_BG_SEL, SM_AMBER);
        }
    }
}

static bool has_ota_ext(const char *name)
{
    const char *dot = strrchr(name, '.');
    if (!dot) return false;
    return (strcasecmp(dot, ".epu") == 0 || strcasecmp(dot, ".epfw") == 0);
}

static void scan_ota_packages(sm_ctx_t *ctx)
{
    ctx->ota_pkg_found = false;
    ctx->ota_pkg_path[0] = '\0';
    ctx->ota_pkg_err[0] = '\0';

    static const char *const k_dirs[2] = { "1:/update", "0:/" };
    for (int d = 0; d < 2 && !ctx->ota_pkg_found; d++) {
        DIR dir;
        if (f_opendir(&dir, k_dirs[d]) != FR_OK) continue;
        FILINFO fno;
        while (f_readdir(&dir, &fno) == FR_OK && fno.fname[0] != '\0') {
            if (fno.fattrib & AM_DIR) continue;
            if (!has_ota_ext(fno.fname)) continue;
            snprintf(ctx->ota_pkg_path, sizeof(ctx->ota_pkg_path), "%s%s%s",
                     k_dirs[d], (k_dirs[d][strlen(k_dirs[d]) - 1U] == '/') ? "" : "/", fno.fname);
            int rc = ota_inspect_file(ctx->ota_pkg_path, &ctx->ota_pkg_info,
                                      ctx->ota_pkg_err, sizeof(ctx->ota_pkg_err));
            if (rc == OTA_OK) {
                ctx->ota_pkg_found = true;
                break;
            }
        }
        f_closedir(&dir);
    }
}

static void refresh_hw_focus(sm_ctx_t *ctx)
{
    for (int i = 0; i < SM_HW_ROW_COUNT; i++) {
        bool is_save_reboot = (i == 3);
        bool sel = (i == ctx->hw_idx);
        if (is_save_reboot) {
            style_row_sel(ctx->hw_rows[i], sel, 0x123850U, SM_ACCENT, 0x81D4FAU);
            lv_obj_t *lbl = lv_obj_get_child(ctx->hw_rows[i], 0);
            if (lbl) lv_obj_set_style_text_color(lbl, lv_color_hex(sel ? 0x06101AU : SM_TEXT_PRI), 0);
        } else {
            style_row_sel(ctx->hw_rows[i], sel, SM_BG_CARD, SM_BG_SEL, SM_ACCENT);
        }
    }
    if (ctx->hw_vals[0]) {
        char rb[16];
        snprintf(rb, sizeof(rb), "v%s", syscfg_board_rev_name(ctx->draft_rev));
        lv_label_set_text(ctx->hw_vals[0], rb);
    }
    if (ctx->hw_vals[1]) {
        lv_label_set_text(ctx->hw_vals[1], screen_label_pretty(ctx->draft_screen));
    }
    if (ctx->hw_vals[2]) {
        lv_label_set_text(ctx->hw_vals[2], ctx->draft_swap_br ? "开启 (即时预览)" : "关闭 (即时预览)");
    }
    if (ctx->hw_note) {
        char nb[192];
        snprintf(nb, sizeof(nb), "%s\n%s",
                 rev_hw_note(ctx->draft_rev), screen_hw_note(ctx->draft_screen));
        lv_label_set_text(ctx->hw_note, nb);
    }
}

static void refresh_confirm_focus(sm_ctx_t *ctx)
{
    if (!ctx->btn_cancel || !ctx->btn_ok) return;
    bool sel_cancel = (ctx->confirm_focus == 0);
    style_row_sel(ctx->btn_cancel, sel_cancel, SM_BG_CARD, SM_BG_SEL, SM_ACCENT);
    style_row_sel(ctx->btn_ok, !sel_cancel, SM_RED_BG, SM_RED, 0xFF8A80U);
    lv_obj_t *lo = lv_obj_get_child(ctx->btn_ok, 0);
    if (lo) lv_obj_set_style_text_color(lo, lv_color_hex(!sel_cancel ? 0xFFFFFFU : 0xFFCDD2U), 0);
}

static void ota_ui_progress_cb(int pct, const char *stage, void *uctx)
{
    sm_ctx_t *ctx = (sm_ctx_t *)uctx;
    if (!ctx) return;
    if (ctx->ota_prog_bar) {
        int max_w = (ctx->ota_prog_max_w > 0) ? ctx->ota_prog_max_w : (300 * s_sm_scale);
        int w = (max_w * (pct < 0 ? 0 : (pct > 100 ? 100 : pct))) / 100;
        lv_obj_set_width(ctx->ota_prog_bar, w);
    }
    if (ctx->ota_prog_pct) {
        char pb[16];
        snprintf(pb, sizeof(pb), "%d%%", pct);
        lv_label_set_text(ctx->ota_prog_pct, pb);
    }
    if (ctx->ota_prog_stg && stage) {
        lv_label_set_text(ctx->ota_prog_stg, stage);
    }
    lv_timer_handler();
}

static void render_view(sm_ctx_t *ctx)
{
    lv_obj_clean(ctx->body);
    memset(ctx->menu_rows, 0, sizeof(ctx->menu_rows));
    memset(ctx->hw_rows, 0, sizeof(ctx->hw_rows));
    memset(ctx->hw_vals, 0, sizeof(ctx->hw_vals));
    memset(ctx->ota_rows, 0, sizeof(ctx->ota_rows));
    ctx->hw_note = NULL;
    ctx->ota_prog_bar = NULL;
    ctx->ota_prog_pct = NULL;
    ctx->ota_prog_stg = NULL;
    ctx->btn_cancel = NULL;
    ctx->btn_ok = NULL;

    syscfg_data_t *cfg = vfs_get_syscfg();
    vfs_status_t vst;
    vfs_storage_get_status(&vst);
    ota_status_t ost;
    (void)ota_get_status(&ost);
    const plat_soc_info_t *soc = plat_soc_get_info();
    const int sc = (ctx->sc > 0) ? ctx->sc : 1;
    const int pad_x = (sc > 1) ? 36 : 16;
    const int cw = ((ctx->scr_w > 0U) ? (int)ctx->scr_w : 360) - pad_x * 2;

    bool booted_sd = (ost.boot_source == EPASS_BOOT_SRC_SD);
    char badge[40];
    if (booted_sd) {
        snprintf(badge, sizeof(badge), "TF 卡 · v%s",
                 syscfg_board_rev_name(cfg ? cfg->board_rev : EPASS_BOARD_REV_0_6));
    } else {
        snprintf(badge, sizeof(badge), "Slot %c · v%s",
                 ost.booted_slot == 0U ? 'A' : 'B',
                 syscfg_board_rev_name(cfg ? cfg->board_rev : EPASS_BOARD_REV_0_6));
    }
    lv_label_set_text(ctx->hdr_badge, badge);

    switch (ctx->view) {
    case SM_VIEW_MENU: {
        lv_label_set_text(ctx->hdr_title, "系统维护 · SYSTEM");
        const mmc_card_info_t *ci = bsp_mmc_get_info();
        bool tf_ok = (ci && ci->sector_count > 0U);

        char v_hw[32], v_ota[32], v_sto[32], v_op[24];
        snprintf(v_hw, sizeof(v_hw), "v%s / %s",
                 syscfg_board_rev_name(cfg ? cfg->board_rev : EPASS_BOARD_REV_0_6),
                 syscfg_screen_name(cfg ? cfg->screen_type : EPASS_SCREEN_LAOWU));
        if (booted_sd) {
            snprintf(v_ota, sizeof(v_ota), "TF 冷启");
        } else {
            snprintf(v_ota, sizeof(v_ota), "Slot %c%s",
                     ost.booted_slot == 0U ? 'A' : 'B',
                     ost.trial_pending ? "(试启)" : "(确认)");
        }
        if (vst.sd_mounted && vst.sd_total_kib > 0U) {
            char sz[24];
            vfs_format_kib_pair(vst.sd_free_kib, vst.sd_total_kib, sz, sizeof(sz));
            snprintf(v_sto, sizeof(v_sto), "TF %s", sz);
        } else if (vst.nand_mounted) {
            vfs_format_kib_pair(vst.nand_free_kib, vst.nand_total_kib, v_sto, sizeof(v_sto));
        } else {
            snprintf(v_sto, sizeof(v_sto), "只读");
        }
#ifdef EPASS_BIGSCREEN_LITE
        snprintf(v_op, sizeof(v_op), "精简模式");
#else
        snprintf(v_op, sizeof(v_op), "%d 位干员", g_prts.operator_count);
#endif

        const char *titles[SM_MENU_COUNT] = {
            "硬件与屏幕版本切换",
            "固件更新 (A/B 槽)",
            "系统与存储总览",
            "同步存储与刷新干员",
            "重跑首次引导向导",
            "格式化 TF 卡数据盘",
            "恢复出厂设置",
            "安全重启设备",
        };
        const char *vals[SM_MENU_COUNT] = {
            v_hw,
            v_ota,
            v_sto,
            v_op,
            (cfg && cfg->hw_configured && cfg->onboarding_done) ? "已完成" : "待引导",
            tf_ok ? "已插卡" : "未插卡",
            "重置配置",
            "立即重启",
        };
        const uint32_t vcols[SM_MENU_COUNT] = {
            SM_ACCENT, SM_GREEN, SM_GREEN, SM_ACCENT,
            SM_TEXT_SEC, tf_ok ? SM_GREEN : SM_TEXT_MUTED,
            SM_AMBER, SM_RED,
        };

        for (int i = 0; i < SM_MENU_COUNT; i++) {
            lv_obj_t *row = lv_obj_create(ctx->body);
            lv_obj_remove_style_all(row);
            lv_obj_set_size(row, cw, 53 * sc);
            lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
            lv_obj_set_style_radius(row, 10 * sc, 0);
            lv_obj_set_style_pad_hor(row, 14 * sc, 0);
            lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
            lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);

            add_lbl(row, titles[i], sm_ftitle(14), SM_TEXT_PRI, 0);
            add_lbl(row, vals[i], sm_fbody(12), vcols[i], 0);
            ctx->menu_rows[i] = row;
        }
        refresh_menu_focus(ctx);
        lv_label_set_text(ctx->footer_lbl, "KEY1/2 选择  ·  KEY3 进入  ·  KEY4 返回");
        break;
    }

    case SM_VIEW_HW_SCREEN: {
        lv_label_set_text(ctx->hdr_title, "硬件与屏幕切换");
        const char *labels[3] = {
            "主板版本",
            "屏幕驱动",
            "红蓝反转",
        };
        for (int i = 0; i < 3; i++) {
            lv_obj_t *row = lv_obj_create(ctx->body);
            lv_obj_remove_style_all(row);
            lv_obj_set_size(row, cw, 58 * sc);
            lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
            lv_obj_set_style_radius(row, 10 * sc, 0);
            lv_obj_set_style_pad_hor(row, 14 * sc, 0);
            lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
            lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);

            add_lbl(row, labels[i], sm_ftitle(15), SM_TEXT_PRI, 0);
            ctx->hw_vals[i] = add_lbl(row, "", sm_fbody(13), SM_ACCENT, 0);
            ctx->hw_rows[i] = row;
        }

        lv_obj_t *note_card = make_card(ctx->body, cw, 12, 12, SM_BG_CARD_ALT, SM_BORDER);
        ctx->hw_note = add_lbl(note_card, "", sm_fbody(13), SM_TEXT_SEC, cw - 24 * sc);

        /* Row 3: Save & Reboot (primary) */
        lv_obj_t *btn_sr = lv_obj_create(ctx->body);
        lv_obj_remove_style_all(btn_sr);
        lv_obj_set_size(btn_sr, cw, 54 * sc);
        lv_obj_set_style_bg_opa(btn_sr, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(btn_sr, 11 * sc, 0);
        lv_obj_set_flex_flow(btn_sr, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(btn_sr, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        add_lbl(btn_sr, "保存配置并安全重启生效", sm_ftitle(15), SM_TEXT_PRI, 0);
        ctx->hw_rows[3] = btn_sr;

        /* Row 4: Save Only */
        lv_obj_t *btn_so = lv_obj_create(ctx->body);
        lv_obj_remove_style_all(btn_so);
        lv_obj_set_size(btn_so, cw, 48 * sc);
        lv_obj_set_style_bg_opa(btn_so, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(btn_so, 11 * sc, 0);
        lv_obj_set_flex_flow(btn_so, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(btn_so, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        add_lbl(btn_so, "仅保存配置（稍后手动重启）", sm_fbody(13), SM_TEXT_SEC, 0);
        ctx->hw_rows[4] = btn_so;

        refresh_hw_focus(ctx);
        lv_label_set_text(ctx->footer_lbl, "KEY1/2 移动  ·  KEY3 切换/保存  ·  KEY4 取消");
        break;
    }

    case SM_VIEW_OTA: {
        lv_label_set_text(ctx->hdr_title, "A/B 固件更新");
        lv_obj_t *c1 = make_card(ctx->body, cw, 14, 12, SM_BG_CARD, SM_BORDER);
        add_lbl(c1, "双分区槽位状态", sm_ftitle(15), SM_ACCENT, cw - 28 * sc);
        char cur_s[48], sa_s[48], sb_s[48];
        snprintf(cur_s, sizeof(cur_s), "Slot %c (%s · %lums)",
                 ost.booted_slot == 0U ? 'A' : 'B',
                 ost.trial_pending ? "试启动" : "已确认",
                 (unsigned long)ost.spl_load_ms);
        snprintf(sa_s, sizeof(sa_s), "%s", ost.slot_a_valid ? ost.slot_a_tag : "空槽位");
        snprintf(sb_s, sizeof(sb_s), "%s", ost.slot_b_valid ? ost.slot_b_tag : "空槽位");
        add_kv_row(c1, "当前主控", soc->soc_name, SM_TEXT_PRI);
        add_kv_row(c1, "当前运行", cur_s, SM_GREEN);
        add_kv_row(c1, "Slot A", sa_s, ost.slot_a_valid ? SM_TEXT_PRI : SM_TEXT_MUTED);
        add_kv_row(c1, "Slot B", sb_s, ost.slot_b_valid ? SM_TEXT_PRI : SM_TEXT_MUTED);

        lv_obj_t *c2 = make_card(ctx->body, cw, 14, 12, SM_BG_CARD_ALT,
                                 ctx->ota_pkg_found ? SM_GREEN : SM_BORDER);
        add_lbl(c2, "本地更新包 (update/ 或 TF 卡)", sm_ftitle(14),
                ctx->ota_pkg_found ? SM_GREEN : SM_AMBER, cw - 28 * sc);
        if (ctx->ota_pkg_found) {
            char pbuf[160];
            snprintf(pbuf, sizeof(pbuf), "%s\n格式: %s  大小: %u KiB\n标签: %s",
                     ctx->ota_pkg_path,
                     ctx->ota_pkg_info.is_epu ? "EPU 通用多架构包" : "EPFW 固件",
                     (unsigned)(ctx->ota_pkg_info.payload_len / 1024U),
                     ctx->ota_pkg_info.build_tag);
            add_lbl(c2, pbuf, sm_fbody(12), SM_TEXT_PRI, cw - 28 * sc);
        } else if (ctx->ota_pkg_err[0]) {
            add_lbl(c2, ctx->ota_pkg_err, sm_fbody(12), SM_AMBER, cw - 28 * sc);
        } else {
            add_lbl(c2, "未发现 .epu / .epfw 更新包。\n请经 MTP 或网页管理器放入 update/ 目录后再进入本页。",
                    sm_fbody(12), SM_TEXT_SEC, cw - 28 * sc);
        }

        char btn_txt[48];
        snprintf(btn_txt, sizeof(btn_txt),
                 ctx->ota_pkg_found ? "写入 Slot %c 并安全重启" : "重新扫描更新包",
                 (ost.booted_slot ^ 1U) == 0U ? 'A' : 'B');
        lv_obj_t *b0 = lv_obj_create(ctx->body);
        lv_obj_remove_style_all(b0);
        lv_obj_set_size(b0, cw, 52 * sc);
        lv_obj_set_style_bg_opa(b0, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(b0, 11 * sc, 0);
        lv_obj_set_flex_flow(b0, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(b0, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        add_lbl(b0, btn_txt, sm_ftitle(15), SM_TEXT_PRI, 0);
        ctx->ota_rows[0] = b0;

        char rb_txt[48];
        uint8_t other = ost.booted_slot ^ 1U;
        bool other_ok = (other == 0U) ? ost.slot_a_valid : ost.slot_b_valid;
        snprintf(rb_txt, sizeof(rb_txt), "手动切回 Slot %c (%s)",
                 other == 0U ? 'A' : 'B', other_ok ? "可用" : "无镜像");
        lv_obj_t *b1 = lv_obj_create(ctx->body);
        lv_obj_remove_style_all(b1);
        lv_obj_set_size(b1, cw, 46 * sc);
        lv_obj_set_style_bg_opa(b1, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(b1, 11 * sc, 0);
        lv_obj_set_flex_flow(b1, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(b1, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        add_lbl(b1, rb_txt, sm_fbody(13), other_ok ? SM_AMBER : SM_TEXT_MUTED, 0);
        ctx->ota_rows[1] = b1;

        lv_obj_t *b2 = lv_obj_create(ctx->body);
        lv_obj_remove_style_all(b2);
        lv_obj_set_size(b2, cw, 44 * sc);
        lv_obj_set_style_bg_opa(b2, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(b2, 11 * sc, 0);
        lv_obj_set_flex_flow(b2, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(b2, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        add_lbl(b2, "重启进入 Bootloader", sm_fbody(13), SM_ACCENT, 0);
        ctx->ota_rows[2] = b2;

        refresh_ota_focus(ctx);
        lv_label_set_text(ctx->footer_lbl, "KEY1/2 选择  ·  KEY3 执行  ·  KEY4 返回");
        break;
    }

    case SM_VIEW_OTA_PROGRESS: {
        lv_label_set_text(ctx->hdr_title, "正在更新固件");
        lv_obj_t *card = make_card(ctx->body, cw, 14, 18, SM_BG_CARD, SM_ACCENT);
        add_lbl(card, "OTA // DO NOT POWER OFF", sm_fbody(12), SM_AMBER, cw - 28 * sc);
        ctx->ota_prog_stg = add_lbl(card, "准备校验更新包...", sm_ftitle(16), SM_TEXT_PRI, cw - 28 * sc);
        ctx->ota_prog_pct = add_lbl(card, "0%", sm_ftitle(22), SM_ACCENT, 0);

        ctx->ota_prog_max_w = cw - 28 * sc;
        lv_obj_t *trk = lv_obj_create(card);
        lv_obj_remove_style_all(trk);
        lv_obj_set_size(trk, ctx->ota_prog_max_w, 14 * sc);
        lv_obj_set_style_bg_color(trk, lv_color_hex(0x1E293BU), 0);
        lv_obj_set_style_bg_opa(trk, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(trk, 7 * sc, 0);
        lv_obj_set_style_clip_corner(trk, true, 0);

        ctx->ota_prog_bar = lv_obj_create(trk);
        lv_obj_remove_style_all(ctx->ota_prog_bar);
        lv_obj_set_size(ctx->ota_prog_bar, 0, 14 * sc);
        lv_obj_set_style_bg_color(ctx->ota_prog_bar, lv_color_hex(SM_ACCENT), 0);
        lv_obj_set_style_bg_opa(ctx->ota_prog_bar, LV_OPA_COVER, 0);

        add_lbl(card, "仅写入非活动槽位，当前运行系统不受影响；写入完成后自动回读校验 CRC32。",
                sm_fbody(12), SM_TEXT_SEC, cw - 28 * sc);
        lv_label_set_text(ctx->footer_lbl, "请勿断电，完成后自动重启...");
        break;
    }

    case SM_VIEW_SYSINFO: {
        lv_label_set_text(ctx->hdr_title, "系统与存储总览");

        lv_obj_t *c1 = make_card(ctx->body, cw, 14, 11, SM_BG_CARD, SM_BORDER);
        add_lbl(c1, "主控、固件与 A/B 引导", sm_ftitle(15), SM_ACCENT, cw - 28 * sc);
        char cpu_s[40], slot_s[40], rev_s[32], scr_s[40];
        snprintf(cpu_s, sizeof(cpu_s), "%s · %luMHz",
                 (soc->soc_id == EPASS_SOC_SUNIV_F1C100S) ? "F1C100s" : "F1C200s",
                 (unsigned long)(bsp_ccu_get_cpu_hz() / 1000000UL));
        snprintf(slot_s, sizeof(slot_s), "Slot %c (%s · seq=%lu)",
                 ost.booted_slot == 0U ? 'A' : 'B',
                 ost.trial_pending ? "试启" : "确认",
                 (unsigned long)ost.bootctrl_seq);
        snprintf(rev_s, sizeof(rev_s), "Rev %s  swap_br=%lu",
                 syscfg_board_rev_name(cfg ? cfg->board_rev : EPASS_BOARD_REV_0_6),
                 (unsigned long)(cfg ? cfg->swap_br : 1U));
        snprintf(scr_s, sizeof(scr_s), "%s", screen_label_pretty(cfg ? cfg->screen_type : 0U));
        add_kv_row(c1, "系统内核", "FreeRTOS 11.3.3", SM_TEXT_PRI);
        add_kv_row(c1, "主控平台", cpu_s, SM_TEXT_PRI);
        add_kv_row(c1, "引导槽位", slot_s, SM_GREEN);
        add_kv_row(c1, "主板硬件", rev_s, SM_TEXT_PRI);
        add_kv_row(c1, "屏幕驱动", scr_s, SM_ACCENT);
        add_kv_row(c1, "开机引导", (cfg && cfg->boot_style) ? "srgnboot BIOS" : "简洁 Logo", SM_TEXT_PRI);
        add_kv_row(c1, "首次向导", (cfg && cfg->hw_configured && cfg->onboarding_done) ? "已完成" : "待引导", SM_TEXT_PRI);

        lv_obj_t *c2 = make_card(ctx->body, cw, 14, 12, SM_BG_CARD_ALT, SM_BORDER);
        add_lbl(c2, "存储、内存与供电", sm_ftitle(15), SM_GREEN, cw - 28 * sc);
        char nand_s[40], tf_s[40], mem_s[48], bat_s[48], op_s[32];
        if (vst.nand_mounted) {
            char sz[28];
            vfs_format_kib_pair(vst.nand_free_kib, vst.nand_total_kib, sz, sizeof(sz));
            snprintf(nand_s, sizeof(nand_s), "可用 %s", sz);
        } else {
            snprintf(nand_s, sizeof(nand_s), "未挂载 / 只读");
        }
        if (vst.sd_mounted) {
            char sz[28];
            vfs_format_kib_pair(vst.sd_free_kib, vst.sd_total_kib, sz, sizeof(sz));
            snprintf(tf_s, sizeof(tf_s), "可用 %s", sz);
        } else if (cfg && cfg->board_rev == EPASS_BOARD_REV_B0_1) {
            snprintf(tf_s, sizeof(tf_s), "无卡槽 (板载XR819)");
        } else {
            snprintf(tf_s, sizeof(tf_s), "未插入");
        }
        struct mallinfo mi = mallinfo();
        snprintf(mem_s, sizeof(mem_s), "Heap用%uM / DMA剩%uM",
                 (unsigned)((size_t)mi.uordblks / (1024U * 1024U)),
                 (unsigned)((bsp_dma_pool_total() - bsp_dma_pool_used()) / (1024U * 1024U)));
        bsp_battery_info_t bat;
        if (bsp_battery_read(&bat) && bat.present) {
            snprintf(bat_s, sizeof(bat_s), "%u.%02u V (%d%%%s)",
                     (unsigned)(bat.voltage_mv / 1000U), (unsigned)((bat.voltage_mv % 1000U) / 10U),
                     bat.percent, bat.charging ? " 充电" : "");
        } else {
            snprintf(bat_s, sizeof(bat_s), "USB 供电中");
        }
#ifdef EPASS_BIGSCREEN_LITE
        snprintf(op_s, sizeof(op_s), "精简版无干员库");
#else
        snprintf(op_s, sizeof(op_s), "%d 位已载入", g_prts.operator_count);
#endif

        add_kv_row(c2, "SPI-NAND", nand_s, vst.nand_mounted ? SM_GREEN : SM_AMBER);
        add_kv_row(c2, "TF 数据卡", tf_s, vst.sd_mounted ? SM_GREEN : SM_TEXT_MUTED);
        add_kv_row(c2, "运行内存", mem_s, SM_TEXT_PRI);
        add_kv_row(c2, "电池供电", bat_s, SM_AMBER);
        add_kv_row(c2, "干员素材", op_s, SM_ACCENT);

        lv_label_set_text(ctx->footer_lbl, "KEY3 / KEY4 返回系统维护");
        break;
    }

    case SM_VIEW_CONFIRM: {
        const char *ctitle = "确认操作";
        const char *cdesc = "";
        const char *cok = "确认执行";
        if (ctx->confirm_act == SM_ACT_FORMAT_TF) {
            ctitle = "确认格式化 TF 卡？";
            cdesc = "将清空 TF 卡上的全部文件并重建 FAT 文件系统及默认目录（assets / apps / dispimg）。不会影响板载 SPI-NAND 数据。";
            cok = "确认格式化 TF 卡";
        } else if (ctx->confirm_act == SM_ACT_FACTORY_RESET) {
            ctitle = "确认恢复出厂设置？";
            cdesc = "将重置主板/屏幕配置、亮度、主题与新手引导标记（下次开机自动进入快速上手），并立即重启。板载干员素材会被保留。";
            cok = "确认重置并重启";
        } else if (ctx->confirm_act == SM_ACT_REBOOT) {
            ctitle = "确认安全重启设备？";
            cdesc = "将先执行 SPI-NAND DHARA FTL 日志同步落盘，然后通过硬件看门狗重启通行证。";
            cok = "立即安全重启";
        } else if (ctx->confirm_act == SM_ACT_OTA_ROLLBACK) {
            ctitle = "确认切换至备用固件槽？";
            cdesc = "将修改 A/B bootctrl 引导槽为另一分区并安全重启。板载干员素材与配置均不受影响。";
            cok = "确认切换并重启";
        }

        lv_label_set_text(ctx->hdr_title, "安全操作确认");
        lv_obj_t *card = make_card(ctx->body, cw, 16, 18, SM_RED_BG, SM_RED);
        add_lbl(card, "WARNING // CONFIRM", sm_fbody(12), SM_AMBER, cw - 32 * sc);
        add_lbl(card, ctitle, sm_ftitle(20), SM_TEXT_PRI, cw - 32 * sc);
        add_lbl(card, cdesc, sm_fbody(14), 0xE2E8F0U, cw - 32 * sc);

        ctx->btn_cancel = lv_obj_create(ctx->body);
        lv_obj_remove_style_all(ctx->btn_cancel);
        lv_obj_set_size(ctx->btn_cancel, cw, 54 * sc);
        lv_obj_set_style_bg_opa(ctx->btn_cancel, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(ctx->btn_cancel, 12 * sc, 0);
        lv_obj_set_flex_flow(ctx->btn_cancel, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(ctx->btn_cancel, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        add_lbl(ctx->btn_cancel, "取消并返回", sm_ftitle(16), SM_TEXT_PRI, 0);

        ctx->btn_ok = lv_obj_create(ctx->body);
        lv_obj_remove_style_all(ctx->btn_ok);
        lv_obj_set_size(ctx->btn_ok, cw, 54 * sc);
        lv_obj_set_style_bg_opa(ctx->btn_ok, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(ctx->btn_ok, 12 * sc, 0);
        lv_obj_set_flex_flow(ctx->btn_ok, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(ctx->btn_ok, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        add_lbl(ctx->btn_ok, cok, sm_ftitle(16), 0xFFCDD2U, 0);

        ctx->confirm_focus = 0; /* Safe default: Cancel */
        refresh_confirm_focus(ctx);
        lv_label_set_text(ctx->footer_lbl, "KEY1/2 切换  ·  KEY3 确认  ·  KEY4 取消");
        break;
    }

    case SM_VIEW_MESSAGE:
    default: {
        lv_label_set_text(ctx->hdr_title, "操作结果");
        lv_obj_t *card = make_card(ctx->body, cw, 16, 18, ctx->msg_bg, ctx->msg_accent);
        add_lbl(card, ctx->msg_title, sm_ftitle(20), SM_TEXT_PRI, cw - 32 * sc);
        add_lbl(card, ctx->msg_body, sm_fbody(14), 0xE2E8F0U, cw - 32 * sc);
        lv_label_set_text(ctx->footer_lbl, "按 KEY3 或 KEY4 返回");
        break;
    }
    }
}

static void show_message(sm_ctx_t *ctx, const char *title, const char *body,
                         uint32_t bg, uint32_t accent, sm_view_t ret_view)
{
    snprintf(ctx->msg_title, sizeof(ctx->msg_title), "%s", title ? title : "");
    snprintf(ctx->msg_body, sizeof(ctx->msg_body), "%s", body ? body : "");
    ctx->msg_bg = bg;
    ctx->msg_accent = accent;
    ctx->msg_ret_view = ret_view;
    ctx->view = SM_VIEW_MESSAGE;
    render_view(ctx);
}

static void open_hw_screen_view(sm_ctx_t *ctx)
{
    syscfg_data_t *cfg = vfs_get_syscfg();
    ctx->draft_rev = cfg ? cfg->board_rev : EPASS_BOARD_REV_0_6;
    ctx->draft_screen = cfg ? cfg->screen_type : EPASS_SCREEN_LAOWU;
    ctx->draft_swap_br = cfg ? cfg->swap_br : 1U;
    ctx->orig_swap_br = (ctx->draft_swap_br != 0U);
    ctx->hw_idx = 0;
    ctx->view = SM_VIEW_HW_SCREEN;
    render_view(ctx);
}

static void open_confirm(sm_ctx_t *ctx, sm_confirm_act_t act)
{
    ctx->confirm_act = act;
    ctx->view = SM_VIEW_CONFIRM;
    render_view(ctx);
}

static void execute_confirmed_action(sm_ctx_t *ctx)
{
    if (ctx->confirm_act == SM_ACT_REBOOT) {
        epass_safe_reboot();
        return;
    }
    if (ctx->confirm_act == SM_ACT_OTA_ROLLBACK) {
        char err[128] = "";
        if (ota_request_rollback(err, sizeof(err)) != OTA_OK) {
            show_message(ctx, "切换槽位失败", err[0] ? err : "无法切换备用槽",
                         SM_RED_BG, SM_RED, SM_VIEW_OTA);
            return;
        }
        epass_safe_reboot();
        return;
    }
    if (ctx->confirm_act == SM_ACT_FACTORY_RESET) {
        syscfg_data_t *cfg = vfs_get_syscfg();
        if (cfg) {
            syscfg_defaults(cfg);
            (void)vfs_save_syscfg();
        }
        epass_safe_reboot();
        return;
    }
    if (ctx->confirm_act == SM_ACT_FORMAT_TF) {
        const mmc_card_info_t *ci = bsp_mmc_get_info();
        if (!ci || ci->sector_count == 0U) {
            show_message(ctx, "格式化取消", "未检测到已插入的 TF 卡。",
                         SM_BG_CARD, SM_AMBER, SM_VIEW_MENU);
            return;
        }
        int fmt_rc = vfs_storage_format_sd_safe();
        if (fmt_rc != 0) {
            char err[96];
            snprintf(err, sizeof(err), "TF 卡格式化失败 (rc=%d)，请检查 TF 卡接触。", fmt_rc);
            show_message(ctx, "TF 卡格式化失败", err, SM_RED_BG, SM_RED, SM_VIEW_MENU);
            return;
        }
        vfs_storage_invalidate_free_cache();
        show_message(ctx, "TF 卡格式化完成",
                     "已按全卡容量安全重建 FAT32 数据区（保留系统引导区）并创建标准目录。",
                     SM_GREEN_BG, SM_GREEN, SM_VIEW_MENU);
    }
}

static void handle_key(sm_ctx_t *ctx, hal_key_t k)
{
    switch (ctx->view) {
    case SM_VIEW_MENU:
        if (k == HAL_KEY_1) {
            ctx->menu_idx = (ctx->menu_idx + SM_MENU_COUNT - 1) % SM_MENU_COUNT;
            refresh_menu_focus(ctx);
        } else if (k == HAL_KEY_2) {
            ctx->menu_idx = (ctx->menu_idx + 1) % SM_MENU_COUNT;
            refresh_menu_focus(ctx);
        } else if (k == HAL_KEY_4) {
            ctx->running = false;
        } else if (k == HAL_KEY_3) {
            switch (ctx->menu_idx) {
            case 0:
                open_hw_screen_view(ctx);
                break;
            case 1:
                scan_ota_packages(ctx);
                ctx->ota_idx = 0;
                ctx->view = SM_VIEW_OTA;
                render_view(ctx);
                break;
            case 2:
                ctx->view = SM_VIEW_SYSINFO;
                render_view(ctx);
                break;
            case 3: {
                int s_rc = vfs_storage_sync_nand();
                (void)ui_host_reload_catalog(vfs_storage_is_sd_mounted());
                char msg[160];
#ifdef EPASS_BIGSCREEN_LITE
                snprintf(msg, sizeof(msg),
                         "SPI-NAND DHARA 日志同步 %s。",
                         s_rc == 0 ? "成功" : "跳过/只读");
#else
                snprintf(msg, sizeof(msg),
                         "SPI-NAND DHARA 日志同步 %s。\n已请求 PRTS 重新扫描全部干员目录（当前 %d 位）。",
                         s_rc == 0 ? "成功" : "跳过/只读", g_prts.operator_count);
#endif
                show_message(ctx, "存储同步完成", msg, SM_GREEN_BG, SM_GREEN, SM_VIEW_MENU);
                break;
            }
            case 4: {
                syscfg_data_t *cfg = vfs_get_syscfg();
                if (cfg) {
                    cfg->hw_configured = 0U;
                    cfg->onboarding_done = 0U;
                    (void)vfs_save_syscfg();
                }
                show_message(ctx, "已重置首次引导",
                             "已重置硬件向导与新手教程标记并同步落盘。\n下次开机将依次进入「首次硬件初始化」与「快速上手」。",
                             SM_GREEN_BG, SM_GREEN, SM_VIEW_MENU);
                break;
            }
            case 5: {
                const mmc_card_info_t *ci = bsp_mmc_get_info();
                if (!ci || ci->sector_count == 0U) {
                    show_message(ctx, "未检测到 TF 卡",
                                 "请插入 TF 卡并重启后再执行格式化操作。",
                                 SM_BG_CARD, SM_AMBER, SM_VIEW_MENU);
                } else {
                    open_confirm(ctx, SM_ACT_FORMAT_TF);
                }
                break;
            }
            case 6:
                open_confirm(ctx, SM_ACT_FACTORY_RESET);
                break;
            case 7:
                open_confirm(ctx, SM_ACT_REBOOT);
                break;
            default:
                break;
            }
        }
        break;

    case SM_VIEW_HW_SCREEN:
        if (k == HAL_KEY_1) {
            ctx->hw_idx = (ctx->hw_idx + SM_HW_ROW_COUNT - 1) % SM_HW_ROW_COUNT;
            refresh_hw_focus(ctx);
        } else if (k == HAL_KEY_2) {
            ctx->hw_idx = (ctx->hw_idx + 1) % SM_HW_ROW_COUNT;
            refresh_hw_focus(ctx);
        } else if (k == HAL_KEY_4) {
            /* Restore original swap_br preview on cancel */
            bsp_disp_set_swap_br(ctx->orig_swap_br);
            ctx->view = SM_VIEW_MENU;
            render_view(ctx);
        } else if (k == HAL_KEY_3) {
            if (ctx->hw_idx == 0) {
                ctx->draft_rev = (ctx->draft_rev + 1U) % 5U;
                refresh_hw_focus(ctx);
            } else if (ctx->hw_idx == 1) {
                ctx->draft_screen = (ctx->draft_screen + 1U) % 7U;
                ctx->draft_swap_br = syscfg_default_swap_br(ctx->draft_screen);
                bsp_disp_set_swap_br(ctx->draft_swap_br != 0U);
                refresh_hw_focus(ctx);
            } else if (ctx->hw_idx == 2) {
                ctx->draft_swap_br = ctx->draft_swap_br ? 0U : 1U;
                bsp_disp_set_swap_br(ctx->draft_swap_br != 0U);
                refresh_hw_focus(ctx);
            } else if (ctx->hw_idx == 3 || ctx->hw_idx == 4) {
                syscfg_data_t *cfg = vfs_get_syscfg();
                if (!cfg) {
                    show_message(ctx, "保存失败", "syscfg 不可用。", SM_RED_BG, SM_RED, SM_VIEW_MENU);
                    break;
                }
                cfg->board_rev = ctx->draft_rev;
                cfg->screen_type = ctx->draft_screen;
                cfg->swap_br = ctx->draft_swap_br;
                if (vfs_save_syscfg() != 0) {
                    show_message(ctx, "保存失败", "写入 SPI-NAND syscfg A/B 失败。",
                                 SM_RED_BG, SM_RED, SM_VIEW_MENU);
                    break;
                }
                if (ctx->hw_idx == 3) {
                    epass_safe_reboot();
                    return;
                }
                char msg[192];
                snprintf(msg, sizeof(msg),
                         "已保存至 syscfg A/B：\n主板: v%s\n屏幕: %s\n红蓝反转: %s\n\n重启设备后主板与屏幕驱动即刻生效。",
                         syscfg_board_rev_name(cfg->board_rev),
                         screen_label_pretty(cfg->screen_type),
                         cfg->swap_br ? "开启" : "关闭");
                show_message(ctx, "硬件配置已保存", msg, SM_GREEN_BG, SM_GREEN, SM_VIEW_MENU);
            }
        }
        break;

    case SM_VIEW_OTA:
        if (k == HAL_KEY_1) {
            ctx->ota_idx = (ctx->ota_idx + SM_OTA_ROW_COUNT - 1) % SM_OTA_ROW_COUNT;
            refresh_ota_focus(ctx);
        } else if (k == HAL_KEY_2) {
            ctx->ota_idx = (ctx->ota_idx + 1) % SM_OTA_ROW_COUNT;
            refresh_ota_focus(ctx);
        } else if (k == HAL_KEY_4) {
            ctx->view = SM_VIEW_MENU;
            render_view(ctx);
        } else if (k == HAL_KEY_3) {
            if (ctx->ota_idx == 0) {
                if (!ctx->ota_pkg_found) {
                    scan_ota_packages(ctx);
                    render_view(ctx);
                } else {
                    ctx->view = SM_VIEW_OTA_PROGRESS;
                    render_view(ctx);
                    lv_timer_handler();
                    char err[160] = "";
                    int rc = ota_flash_file(ctx->ota_pkg_path, ota_ui_progress_cb, ctx, err, sizeof(err));
                    if (rc == OTA_OK) {
                        vTaskDelay(pdMS_TO_TICKS(300));
                        epass_safe_reboot();
                        return;
                    }
                    show_message(ctx, "OTA 更新失败",
                                 err[0] ? err : "写入或校验失败，当前系统槽未被修改。",
                                 SM_RED_BG, SM_RED, SM_VIEW_OTA);
                }
            } else if (ctx->ota_idx == 1) {
                open_confirm(ctx, SM_ACT_OTA_ROLLBACK);
            } else if (ctx->ota_idx == 2) {
                if (ota_request_bootloader() == OTA_OK) {
                    vTaskDelay(pdMS_TO_TICKS(150));
                    epass_safe_reboot();
                    return;
                }
                show_message(ctx, "Bootloader 触发失败",
                             "写入 bootctrl 元数据失败，请检查 SPI-NAND 状态。",
                             SM_RED_BG, SM_RED, SM_VIEW_OTA);
            }
        }
        break;

    case SM_VIEW_OTA_PROGRESS:
        break;

    case SM_VIEW_SYSINFO:
        if (k == HAL_KEY_3 || k == HAL_KEY_4) {
            ctx->view = SM_VIEW_MENU;
            render_view(ctx);
        }
        break;

    case SM_VIEW_CONFIRM:
        if (k == HAL_KEY_1 || k == HAL_KEY_2) {
            ctx->confirm_focus = (ctx->confirm_focus == 0) ? 1 : 0;
            refresh_confirm_focus(ctx);
        } else if (k == HAL_KEY_4) {
            ctx->view = SM_VIEW_MENU;
            render_view(ctx);
        } else if (k == HAL_KEY_3) {
            if (ctx->confirm_focus == 0) {
                ctx->view = SM_VIEW_MENU;
                render_view(ctx);
            } else {
                execute_confirmed_action(ctx);
            }
        }
        break;

    case SM_VIEW_MESSAGE:
    default:
        if (k == HAL_KEY_3 || k == HAL_KEY_4) {
            ctx->view = ctx->msg_ret_view;
            render_view(ctx);
        }
        break;
    }
}

int app_system_maintenance_main(void)
{
    sm_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.running = true;
    ctx.view = SM_VIEW_MENU;

    hal_input_t input;
    (void)hal_input_init(&input);

    bsp_disp_layer_enable(2, true);
    bsp_disp_commit();

    ctx.scr_w = DISP_SAFE_WIDTH;
    ctx.scr_h = DISP_SAFE_HEIGHT;
    bsp_disp_get_safe_size(&ctx.scr_w, &ctx.scr_h);
    ctx.sc = (ctx.scr_w >= 640U) ? 2 : 1;
    s_sm_scale = ctx.sc;
    const int sc = ctx.sc;
    const int W = (int)ctx.scr_w;
    const int H = (int)ctx.scr_h;
    const int pad_x = (sc > 1) ? 36 : 16;
    const int hdr_h = 60 * sc;
    const int ftr_h = 54 * sc;
    const int body_y = hdr_h + 4 * sc;
    const int body_h = H - body_y - ftr_h - 2 * sc;

    lv_obj_t *scr = lv_screen_active();
    lv_obj_remove_style_all(scr);
    lv_obj_set_style_bg_color(scr, lv_color_hex(SM_BG_MAIN), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    ctx.root = lv_obj_create(scr);
    lv_obj_remove_style_all(ctx.root);
    lv_obj_set_size(ctx.root, W, H);
    lv_obj_set_style_bg_color(ctx.root, lv_color_hex(SM_BG_MAIN), 0);
    lv_obj_set_style_bg_opa(ctx.root, LV_OPA_COVER, 0);
    lv_obj_clear_flag(ctx.root, LV_OBJ_FLAG_SCROLLABLE);

    /* Top Header */
    lv_obj_t *hdr = lv_obj_create(ctx.root);
    lv_obj_remove_style_all(hdr);
    lv_obj_set_pos(hdr, 0, 0);
    lv_obj_set_size(hdr, W, hdr_h);
    lv_obj_set_style_bg_color(hdr, lv_color_hex(SM_BG_HDR), 0);
    lv_obj_set_style_bg_opa(hdr, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(hdr, lv_color_hex(SM_BORDER), 0);
    lv_obj_set_style_border_width(hdr, sc, 0);
    lv_obj_set_style_border_side(hdr, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_clear_flag(hdr, LV_OBJ_FLAG_SCROLLABLE);

    ctx.hdr_title = add_lbl(hdr, "系统维护 · SYSTEM", sm_ftitle(16), SM_ACCENT, 0);
    lv_obj_align(ctx.hdr_title, LV_ALIGN_LEFT_MID, pad_x, 0);

    ctx.hdr_badge = add_lbl(hdr, "", sm_fbody(12), SM_TEXT_SEC, 0);
    lv_obj_align(ctx.hdr_badge, LV_ALIGN_RIGHT_MID, -pad_x, 0);

    /* Main Content Container */
    ctx.body = lv_obj_create(ctx.root);
    lv_obj_remove_style_all(ctx.body);
    lv_obj_set_pos(ctx.body, 0, body_y);
    lv_obj_set_size(ctx.body, W, body_h);
    lv_obj_set_style_pad_hor(ctx.body, pad_x, 0);
    lv_obj_set_style_pad_ver(ctx.body, 10 * sc, 0);
    lv_obj_set_style_pad_row(ctx.body, 8 * sc, 0);
    lv_obj_set_flex_flow(ctx.body, LV_FLEX_FLOW_COLUMN);
    lv_obj_clear_flag(ctx.body, LV_OBJ_FLAG_SCROLLABLE);

    /* Bottom Footer */
    lv_obj_t *ftr = lv_obj_create(ctx.root);
    lv_obj_remove_style_all(ftr);
    lv_obj_set_pos(ftr, 0, H - ftr_h);
    lv_obj_set_size(ftr, W, ftr_h);
    lv_obj_set_style_bg_color(ftr, lv_color_hex(SM_BG_HDR), 0);
    lv_obj_set_style_bg_opa(ftr, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(ftr, lv_color_hex(SM_BORDER), 0);
    lv_obj_set_style_border_width(ftr, sc, 0);
    lv_obj_set_style_border_side(ftr, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_flex_flow(ftr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(ftr, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(ftr, LV_OBJ_FLAG_SCROLLABLE);

    ctx.footer_lbl = add_lbl(ftr, "", sm_fbody(13), SM_TEXT_SEC, 0);

    render_view(&ctx);
    lv_timer_handler();

    while (ctx.running && !hal_freertos_stop_requested()) {
        hal_input_event_t ev;
        while (hal_input_next_event(&input, &ev)) {
            if (ev.pressed && !ev.repeat) {
                handle_key(&ctx, ev.key);
                if (!ctx.running) break;
            }
        }
        lv_timer_handler();
        vTaskDelay(pdMS_TO_TICKS(16));
    }

    hal_input_destroy(&input);
    return 0;
}
