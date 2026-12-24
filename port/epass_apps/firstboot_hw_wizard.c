/*
 * ArkEPass FreeRTOS Next — Universal First-Boot Hardware & Screen Selection Wizard
 *
 * Launched automatically on a fresh universal flash (syscfg.hw_configured == 0),
 * inspired by Arch firmware's epass-firstboot-select, upgraded to Sable Ops Next UI:
 *  - Live top R / G / B / L>R calibration strip to verify color order & orientation
 *  - Probed SoC / DRAM / A/B Slot identity banner
 *  - Selectable board_rev (v0.2/0.3/0.5/0.6), screen_type (all 6 drivers incl. hg4274),
 *    and live swap_br preview
 *  - "立即点亮测试当前屏幕" live TCON/SPI panel re-init without rebooting
 *  - UART0 serial blind-setup commands ('firstboot rev/screen/swap/preview/confirm')
 *  - Saves syscfg (hw_configured = 1); safe-reboots if rev/screen changed, or transitions
 *    directly into the 7-page "快速上手" onboarding tutorial!
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

#include "lvgl.h"
#include "bsp_disp.h"
#include "bsp_lradc.h"
#include "hal_input.h"
#include "ota_updater.h"
#include "plat_soc.h"
#include "syscfg.h"
#include "ui/font_registry.h"
#include "vfs_storage.h"
#include "epass_apps_rtos.h"

extern bool hal_freertos_stop_requested(void);
#include "ui_host.h"
extern uint32_t *ui_host_get_scanout_fb(void);
extern void quick_start_set_first_boot_mode(bool is_first_boot);

#define FB_BG_MAIN      0x0B1018U
#define FB_BG_HDR       0x0E1622U
#define FB_BG_CARD      0x141E2DU
#define FB_BG_CARD_ALT  0x1A2638U
#define FB_BG_SEL       0x15354EU
#define FB_BORDER       0x2A3B52U
#define FB_ACCENT       0x29B6F6U
#define FB_GREEN        0x66BB6AU
#define FB_AMBER        0xFFB74DU
#define FB_TEXT_PRI     0xF1F5F9U
#define FB_TEXT_SEC     0x94A3B8U

#define FB_ROW_COUNT    5

typedef struct {
    bool     running;
    int      focus;
    uint32_t init_rev;
    uint32_t init_screen;
    uint32_t draft_rev;
    uint32_t draft_screen;
    uint32_t draft_swap_br;
    bool     preview_applied;

    lv_obj_t *rows[FB_ROW_COUNT];
    lv_obj_t *vals[3];
    lv_obj_t *note_lbl;
    lv_obj_t *status_lbl;
} fb_ctx_t;

/* Thread-safe remote control mailbox for UART0 blind-setup CLI ('firstboot ...') */
typedef struct {
    volatile bool     pending;
    volatile int      set_rev;    /* -1 = unchanged, 0..EPASS_BOARD_REV_B0_1 */
    volatile int      set_screen; /* -1 = unchanged, 0..EPASS_SCREEN_LCD10_SSD2828 */
    volatile int      set_swap;   /* -1 = unchanged, 0..1 */
    volatile bool     do_preview;
    volatile bool     do_confirm;
} fb_remote_req_t;

static fb_remote_req_t s_remote_req;
static volatile bool   s_wizard_active = false;
static int             s_fb_scale = 1;

bool firstboot_wizard_is_active(void)
{
    return s_wizard_active;
}

void firstboot_wizard_remote_set(int rev, int screen, int swap_br, bool preview, bool confirm)
{
    taskENTER_CRITICAL();
    s_remote_req.set_rev    = rev;
    s_remote_req.set_screen = screen;
    s_remote_req.set_swap   = swap_br;
    s_remote_req.do_preview = preview;
    s_remote_req.do_confirm = confirm;
    s_remote_req.pending    = true;
    taskEXIT_CRITICAL();
}

static const lv_font_t *fb_ftitle(int sz)
{
    const lv_font_t *f = font_get(FONT_TITLE, sz * s_fb_scale);
    return f ? f : lv_font_get_default();
}

static const lv_font_t *fb_fbody(int sz)
{
    const lv_font_t *f = font_get(FONT_BODY, sz * s_fb_scale);
    return f ? f : lv_font_get_default();
}

static const char *fb_screen_label(uint32_t scr)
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

static const char *fb_rev_note(uint32_t rev)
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

static const char *fb_screen_note(uint32_t scr)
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

static void print_serial_prompt(const fb_ctx_t *ctx)
{
    printf("[firstboot] rev=v%s screen=%s swap_br=%lu | UART blind cmds: "
           "'firstboot rev <0.2|0.3|0.5|0.6|b0.1>', 'firstboot screen <laowu|hsd|boe|boe_035|hsd_nv3052|hg4274|lcd10>', "
           "'firstboot swap <0|1>', 'firstboot preview', 'firstboot confirm'\n",
           syscfg_board_rev_name(ctx->draft_rev),
           syscfg_screen_name(ctx->draft_screen),
           (unsigned long)ctx->draft_swap_br);
}

static void refresh_ui(fb_ctx_t *ctx)
{
    for (int i = 0; i < FB_ROW_COUNT; i++) {
        bool sel = (i == ctx->focus);
        if (i == 4) {
            lv_obj_set_style_bg_color(ctx->rows[i], lv_color_hex(sel ? FB_ACCENT : 0x123850U), 0);
            lv_obj_set_style_border_color(ctx->rows[i], lv_color_hex(sel ? 0x81D4FAU : FB_ACCENT), 0);
            lv_obj_set_style_border_width(ctx->rows[i], (sel ? 2 : 1) * s_fb_scale, 0);
            lv_obj_t *l = lv_obj_get_child(ctx->rows[i], 0);
            if (l) lv_obj_set_style_text_color(l, lv_color_hex(sel ? 0x06101AU : FB_TEXT_PRI), 0);
        } else if (i == 3) {
            lv_obj_set_style_bg_color(ctx->rows[i], lv_color_hex(sel ? 0x1C3A2CU : FB_BG_CARD_ALT), 0);
            lv_obj_set_style_border_color(ctx->rows[i], lv_color_hex(sel ? FB_GREEN : FB_BORDER), 0);
            lv_obj_set_style_border_width(ctx->rows[i], (sel ? 2 : 1) * s_fb_scale, 0);
        } else {
            lv_obj_set_style_bg_color(ctx->rows[i], lv_color_hex(sel ? FB_BG_SEL : FB_BG_CARD), 0);
            lv_obj_set_style_border_color(ctx->rows[i], lv_color_hex(sel ? FB_ACCENT : FB_BORDER), 0);
            lv_obj_set_style_border_width(ctx->rows[i], (sel ? 2 : 1) * s_fb_scale, 0);
        }
    }

    char rb[16];
    snprintf(rb, sizeof(rb), "v%s", syscfg_board_rev_name(ctx->draft_rev));
    lv_label_set_text(ctx->vals[0], rb);
    lv_label_set_text(ctx->vals[1], fb_screen_label(ctx->draft_screen));
    lv_label_set_text(ctx->vals[2], ctx->draft_swap_br ? "开启 (即时)" : "关闭 (即时)");

    char nb[192];
    snprintf(nb, sizeof(nb), "%s\n%s",
             fb_rev_note(ctx->draft_rev), fb_screen_note(ctx->draft_screen));
    lv_label_set_text(ctx->note_lbl, nb);
}

static void apply_live_preview(fb_ctx_t *ctx)
{
    printf("[firstboot] live panel preview: rev=v%s screen=%s swap_br=%lu\n",
           syscfg_board_rev_name(ctx->draft_rev),
           syscfg_screen_name(ctx->draft_screen),
           (unsigned long)ctx->draft_swap_br);
    (void)bsp_disp_init(ctx->draft_rev, ctx->draft_screen, ctx->draft_swap_br != 0U);
    if (ui_host_get_scanout_fb()) {
        bsp_disp_layer_enable(1, false);
        ui_host_bind_ui_layer();
        bsp_disp_layer_enable(2, true);
        bsp_disp_commit();
    }
    ctx->preview_applied = true;
    lv_label_set_text(ctx->status_lbl, "已实时重初始化屏幕驱动，请观察上方红/绿/蓝校准条");
    lv_obj_set_style_text_color(ctx->status_lbl, lv_color_hex(FB_GREEN), 0);
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(NULL);
}

static void confirm_and_finish(fb_ctx_t *ctx)
{
    syscfg_data_t *cfg = vfs_get_syscfg();
    bool need_reboot = (ctx->draft_rev != ctx->init_rev) ||
                       (ctx->draft_screen != ctx->init_screen);
    if (cfg) {
        cfg->board_rev     = ctx->draft_rev;
        cfg->screen_type   = ctx->draft_screen;
        cfg->swap_br       = ctx->draft_swap_br;
        cfg->hw_configured = 1U;
        (void)vfs_save_syscfg();
        printf("[firstboot] saved hw_configured=1 rev=v%s screen=%s swap_br=%lu (reboot=%d)\n",
               syscfg_board_rev_name(cfg->board_rev),
               syscfg_screen_name(cfg->screen_type),
               (unsigned long)cfg->swap_br,
               need_reboot ? 1 : 0);
    }

    if (need_reboot) {
        lv_label_set_text(ctx->status_lbl, "配置已落盘，正在安全重启应用新硬件驱动...");
        lv_timer_handler();
        vTaskDelay(pdMS_TO_TICKS(150));
        epass_safe_reboot();
        return;
    }

    /* Hardware matches current active driver -> exit cleanly; ui_host.c will
     * automatically launch the 7-page "快速上手" onboarding tutorial next! */
    ctx->running = false;
}

static void handle_key(fb_ctx_t *ctx, hal_key_t k)
{
    if (k == HAL_KEY_1) {
        ctx->focus = (ctx->focus + FB_ROW_COUNT - 1) % FB_ROW_COUNT;
        refresh_ui(ctx);
    } else if (k == HAL_KEY_2) {
        ctx->focus = (ctx->focus + 1) % FB_ROW_COUNT;
        refresh_ui(ctx);
    } else if (k == HAL_KEY_3) {
        if (ctx->focus == 0) {
            ctx->draft_rev = (ctx->draft_rev + 1U) % 5U;
            refresh_ui(ctx);
            print_serial_prompt(ctx);
        } else if (ctx->focus == 1) {
            ctx->draft_screen = (ctx->draft_screen + 1U) % 7U;
            ctx->draft_swap_br = syscfg_default_swap_br(ctx->draft_screen);
            bsp_disp_set_swap_br(ctx->draft_swap_br != 0U);
            refresh_ui(ctx);
            print_serial_prompt(ctx);
        } else if (ctx->focus == 2) {
            ctx->draft_swap_br = ctx->draft_swap_br ? 0U : 1U;
            bsp_disp_set_swap_br(ctx->draft_swap_br != 0U);
            refresh_ui(ctx);
            print_serial_prompt(ctx);
        } else if (ctx->focus == 3) {
            apply_live_preview(ctx);
        } else if (ctx->focus == 4) {
            confirm_and_finish(ctx);
        }
    } else if (k == HAL_KEY_4) {
        /* Quick confirm shortcut only when already configured before (re-entry from sysmaint) */
        syscfg_data_t *cfg = vfs_get_syscfg();
        if (cfg && cfg->hw_configured) {
            bsp_disp_set_swap_br(cfg->swap_br != 0U);
            ctx->running = false;
        }
    }
}

int app_firstboot_hw_main(void)
{
    fb_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    syscfg_data_t *cfg = vfs_get_syscfg();
    ctx.running       = true;
    ctx.focus         = 0;
    ctx.init_rev      = cfg ? cfg->board_rev : EPASS_BOARD_REV_0_6;
    ctx.init_screen   = cfg ? cfg->screen_type : EPASS_SCREEN_LAOWU;
    ctx.draft_rev     = ctx.init_rev;
    ctx.draft_screen  = ctx.init_screen;
    ctx.draft_swap_br = cfg ? cfg->swap_br : 1U;

    memset(&s_remote_req, 0, sizeof(s_remote_req));
    s_wizard_active = true;

    hal_input_t input;
    (void)hal_input_init(&input);

    bsp_disp_layer_enable(2, true);
    bsp_disp_commit();

    uint32_t sw = DISP_SAFE_WIDTH, sh = DISP_SAFE_HEIGHT;
    bsp_disp_get_safe_size(&sw, &sh);
    s_fb_scale = (sw >= 640U) ? 2 : 1;
    const int sc = s_fb_scale;
    const int W = (int)sw;
    const int H = (int)sh;
    const int pad_x = (sc > 1) ? 36 : 16;
    const int hdr_h = 56 * sc;
    const int ftr_h = 52 * sc;
    const int body_y = hdr_h + 2 * sc;
    const int body_h = H - body_y - ftr_h - 2 * sc;

    lv_obj_t *scr = lv_screen_active();
    lv_obj_remove_style_all(scr);
    lv_obj_set_style_bg_color(scr, lv_color_hex(FB_BG_MAIN), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *root = lv_obj_create(scr);
    lv_obj_remove_style_all(root);
    lv_obj_set_size(root, W, H);
    lv_obj_set_style_bg_color(root, lv_color_hex(FB_BG_MAIN), 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);

    /* Header */
    lv_obj_t *hdr = lv_obj_create(root);
    lv_obj_remove_style_all(hdr);
    lv_obj_set_pos(hdr, 0, 0);
    lv_obj_set_size(hdr, W, hdr_h);
    lv_obj_set_style_bg_color(hdr, lv_color_hex(FB_BG_HDR), 0);
    lv_obj_set_style_bg_opa(hdr, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(hdr, lv_color_hex(FB_BORDER), 0);
    lv_obj_set_style_border_width(hdr, sc, 0);
    lv_obj_set_style_border_side(hdr, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_clear_flag(hdr, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *ht = add_lbl(hdr, "首次硬件初始化", fb_ftitle(16), FB_ACCENT, 0);
    lv_obj_align(ht, LV_ALIGN_LEFT_MID, pad_x, 0);

    const plat_soc_info_t *soc = plat_soc_get_info();
    ota_status_t ost;
    (void)ota_get_status(&ost);
    char badge[48];
    snprintf(badge, sizeof(badge), "%s · Slot %c",
             (soc->soc_id == EPASS_SOC_SUNIV_F1C100S) ? "F1C100s" : "F1C200s",
             ost.booted_slot == 0U ? 'A' : 'B');
    lv_obj_t *hb = add_lbl(hdr, badge, fb_fbody(12), FB_TEXT_SEC, 0);
    lv_obj_align(hb, LV_ALIGN_RIGHT_MID, -pad_x, 0);

    /* Main Column */
    lv_obj_t *body = lv_obj_create(root);
    lv_obj_remove_style_all(body);
    lv_obj_set_pos(body, 0, body_y);
    lv_obj_set_size(body, W, body_h);
    lv_obj_set_style_pad_hor(body, pad_x, 0);
    lv_obj_set_style_pad_ver(body, 10 * sc, 0);
    lv_obj_set_style_pad_row(body, 8 * sc, 0);
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_COLUMN);
    lv_obj_clear_flag(body, LV_OBJ_FLAG_SCROLLABLE);

    const int cw = W - pad_x * 2;

    /* Top R / G / B / Orientation Calibration Bar */
    lv_obj_t *cal = lv_obj_create(body);
    lv_obj_remove_style_all(cal);
    lv_obj_set_size(cal, cw, 30 * sc);
    lv_obj_set_style_radius(cal, 8 * sc, 0);
    lv_obj_set_style_clip_corner(cal, true, 0);
    lv_obj_set_flex_flow(cal, LV_FLEX_FLOW_ROW);
    lv_obj_clear_flag(cal, LV_OBJ_FLAG_SCROLLABLE);

    static const struct { const char *txt; uint32_t bg; uint32_t fg; } k_bars[4] = {
        { "红 RED",   0xE53935U, 0xFFFFFFU },
        { "绿 GRN",   0x43A047U, 0xFFFFFFU },
        { "蓝 BLU",   0x1E88E5U, 0xFFFFFFU },
        { "L > R",    0xE2E8F0U, 0x0B1018U },
    };
    for (int i = 0; i < 4; i++) {
        lv_obj_t *b = lv_obj_create(cal);
        lv_obj_remove_style_all(b);
        lv_obj_set_size(b, cw / 4, 30 * sc);
        lv_obj_set_style_bg_color(b, lv_color_hex(k_bars[i].bg), 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        lv_obj_set_flex_flow(b, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        add_lbl(b, k_bars[i].txt, fb_fbody(12), k_bars[i].fg, 0);
    }

    /* Probed SoC & Instruction line */
    char soc_line[96];
    snprintf(soc_line, sizeof(soc_line), "已识别主控: %s (%lu MiB · %s)",
             soc->soc_name, (unsigned long)soc->dram_mib, soc->arch_name);
    ctx.status_lbl = add_lbl(body, soc_line, fb_fbody(12), FB_AMBER, cw);

    /* Rows 0..2: rev, screen, swap_br */
    static const char *const k_labels[3] = { "主板版本", "屏幕驱动", "红蓝反转" };
    for (int i = 0; i < 3; i++) {
        lv_obj_t *row = lv_obj_create(body);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, cw, 54 * sc);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(row, 10 * sc, 0);
        lv_obj_set_style_pad_hor(row, 14 * sc, 0);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);

        add_lbl(row, k_labels[i], fb_ftitle(15), FB_TEXT_PRI, 0);
        ctx.vals[i] = add_lbl(row, "", fb_fbody(13), FB_ACCENT, 0);
        ctx.rows[i] = row;
    }

    /* Hardware pinout & timing note card */
    lv_obj_t *nc = lv_obj_create(body);
    lv_obj_remove_style_all(nc);
    lv_obj_set_size(nc, cw, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(nc, lv_color_hex(FB_BG_CARD_ALT), 0);
    lv_obj_set_style_bg_opa(nc, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(nc, lv_color_hex(FB_BORDER), 0);
    lv_obj_set_style_border_width(nc, sc, 0);
    lv_obj_set_style_radius(nc, 10 * sc, 0);
    lv_obj_set_style_pad_hor(nc, 12 * sc, 0);
    lv_obj_set_style_pad_ver(nc, 10 * sc, 0);
    lv_obj_clear_flag(nc, LV_OBJ_FLAG_SCROLLABLE);
    ctx.note_lbl = add_lbl(nc, "", fb_fbody(12), FB_TEXT_SEC, cw - 24 * sc);

    /* Row 3: Live Panel Preview */
    lv_obj_t *btn_prev = lv_obj_create(body);
    lv_obj_remove_style_all(btn_prev);
    lv_obj_set_size(btn_prev, cw, 46 * sc);
    lv_obj_set_style_bg_opa(btn_prev, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(btn_prev, 10 * sc, 0);
    lv_obj_set_flex_flow(btn_prev, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(btn_prev, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    add_lbl(btn_prev, "立即点亮测试当前屏幕（不重启）", fb_fbody(13), FB_GREEN, 0);
    ctx.rows[3] = btn_prev;

    /* Row 4: Confirm & Continue */
    lv_obj_t *btn_ok = lv_obj_create(body);
    lv_obj_remove_style_all(btn_ok);
    lv_obj_set_size(btn_ok, cw, 54 * sc);
    lv_obj_set_style_bg_opa(btn_ok, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(btn_ok, 11 * sc, 0);
    lv_obj_set_flex_flow(btn_ok, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(btn_ok, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    add_lbl(btn_ok, "确认硬件配置并继续", fb_ftitle(16), FB_TEXT_PRI, 0);
    ctx.rows[4] = btn_ok;

    /* Footer */
    lv_obj_t *ftr = lv_obj_create(root);
    lv_obj_remove_style_all(ftr);
    lv_obj_set_pos(ftr, 0, H - ftr_h);
    lv_obj_set_size(ftr, W, ftr_h);
    lv_obj_set_style_bg_color(ftr, lv_color_hex(FB_BG_HDR), 0);
    lv_obj_set_style_bg_opa(ftr, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(ftr, lv_color_hex(FB_BORDER), 0);
    lv_obj_set_style_border_width(ftr, sc, 0);
    lv_obj_set_style_border_side(ftr, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_flex_flow(ftr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(ftr, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(ftr, LV_OBJ_FLAG_SCROLLABLE);
    add_lbl(ftr, "KEY1/2 移动  ·  KEY3 切换/确认  ·  串口可用", fb_fbody(12), FB_TEXT_SEC, 0);

    refresh_ui(&ctx);
    print_serial_prompt(&ctx);
    lv_timer_handler();

    while (ctx.running && !hal_freertos_stop_requested()) {
        if (s_remote_req.pending) {
            fb_remote_req_t req;
            taskENTER_CRITICAL();
            req = s_remote_req;
            s_remote_req.pending = false;
            taskEXIT_CRITICAL();

            if (req.set_rev >= 0 && req.set_rev <= (int)EPASS_BOARD_REV_B0_1) {
                ctx.draft_rev = (uint32_t)req.set_rev;
            }
            if (req.set_screen >= 0 && req.set_screen <= (int)EPASS_SCREEN_LCD10_SSD2828) {
                ctx.draft_screen = (uint32_t)req.set_screen;
                if (req.set_swap < 0) {
                    ctx.draft_swap_br = syscfg_default_swap_br(ctx.draft_screen);
                    bsp_disp_set_swap_br(ctx.draft_swap_br != 0U);
                }
            }
            if (req.set_swap >= 0 && req.set_swap <= 1) {
                ctx.draft_swap_br = (uint32_t)req.set_swap;
                bsp_disp_set_swap_br(ctx.draft_swap_br != 0U);
            }
            refresh_ui(&ctx);
            if (req.do_preview) {
                apply_live_preview(&ctx);
            }
            if (req.do_confirm) {
                confirm_and_finish(&ctx);
                if (!ctx.running) break;
            }
        }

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

    s_wizard_active = false;
    hal_input_destroy(&input);
    return 0;
}
