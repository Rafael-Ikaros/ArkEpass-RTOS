/*
 * ArkEPass FreeRTOS Next — "电脑性能监控" (PC Hardware Performance Monitor)
 *
 * Receives 128-byte PCM1 binary telemetry over USB RNDIS UDP :9001 from the
 * unified ArkEPass Desktop Toolbox and renders 3 switchable Sable Ops views
 * in BOTH Horizontal Landscape (640x360, default) and Vertical Portrait (360x640)!
 *
 * Controls:
 *   KEY1 / KEY2 : Switch views (总览仪表 / 实时曲线 / 桌面大字)
 *   KEY3        : Live toggle 横屏 (640x360) <-> 竖屏 (360x640)
 *   KEY4        : Exit & automatically restore previous USB mode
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
#include "bsp_timer.h"
#include "hal_input.h"
#include "net_service.h"
#include "pcmon_proto.h"
#include "ui/font_registry.h"
#include "ui_host.h"
#include "usb_service.h"

extern bool hal_freertos_stop_requested(void);

#define PM_BG_MAIN     0x0B1018U
#define PM_BG_CARD     0x141E2DU
#define PM_BG_CARD2    0x1A2638U
#define PM_BORDER      0x2A3B52U
#define PM_CYAN        0x38BDF8U
#define PM_AMBER       0xFFB74DU
#define PM_GREEN       0x4ADE80U
#define PM_TEXT_PRI    0xF1F5F9U
#define PM_TEXT_SEC    0x94A3B8U
#define PM_TEXT_MUTED  0x64748BU

#define PM_VIEW_COUNT  3
#define PM_CHART_PTS   60

typedef struct {
    pcmon_packet_t latest;
    uint64_t       last_rx_us;
    uint32_t       rx_count;
    bool           dirty;

    int            view;
    bool           landscape;
    bool           connected_ui;
    uint16_t       cpu_peak_x10;
    uint16_t       gpu_peak_x10;
    uint8_t        hist_cpu[PM_CHART_PTS];
    uint8_t        hist_gpu[PM_CHART_PTS];

    lv_obj_t      *root;
    lv_obj_t      *hdr_status;
    lv_obj_t      *hdr_host;
    lv_obj_t      *view_pills[PM_VIEW_COUNT];
    lv_obj_t      *wait_card;
    lv_obj_t      *wait_net_lbl;

    /* View 0: Overview */
    lv_obj_t      *v0_cont;
    lv_obj_t      *cpu_val_lbl;
    lv_obj_t      *cpu_sub_lbl;
    lv_obj_t      *cpu_bar;
    lv_obj_t      *gpu_name_lbl;
    lv_obj_t      *gpu_val_lbl;
    lv_obj_t      *gpu_sub_lbl;
    lv_obj_t      *gpu_bar;
    lv_obj_t      *ram_val_lbl;
    lv_obj_t      *ram_bar;
    lv_obj_t      *net_val_lbl;
    lv_obj_t      *disk_val_lbl;
    lv_obj_t      *clock_lbl;

    /* View 1: Chart */
    lv_obj_t      *v1_cont;
    lv_obj_t      *chart;
    lv_chart_series_t *ser_cpu;
    lv_chart_series_t *ser_gpu;
    lv_obj_t      *chart_stat_lbl;

    /* View 2: Big Digit */
    lv_obj_t      *v2_cont;
    lv_obj_t      *big_cpu_lbl;
    lv_obj_t      *big_cpu_temp;
    lv_obj_t      *big_gpu_lbl;
    lv_obj_t      *big_gpu_temp;
    lv_obj_t      *big_ram_lbl;
    lv_obj_t      *big_net_lbl;
} pcmon_ctx_t;

static int s_pm_scale = 1;

static const lv_font_t *pm_font_title(int sz)
{
    const lv_font_t *f = font_get(FONT_TITLE, sz * s_pm_scale);
    return f ? f : lv_font_get_default();
}

static const lv_font_t *pm_font_body(int sz)
{
    const lv_font_t *f = font_get(FONT_BODY, sz * s_pm_scale);
    return f ? f : lv_font_get_default();
}

static void pm_fmt_rate(char *out, size_t sz, uint32_t kbps)
{
    if (kbps >= 1024U) {
        snprintf(out, sz, "%lu.%lu MB/s",
                 (unsigned long)(kbps / 1024U),
                 (unsigned long)(((kbps % 1024U) * 10U) / 1024U));
    } else {
        snprintf(out, sz, "%lu KB/s", (unsigned long)kbps);
    }
}

static void pm_udp_cb(const uint8_t *data, uint16_t len,
                      uint32_t src_ip_be, uint16_t src_port, void *user)
{
    (void)src_ip_be;
    (void)src_port;
    pcmon_ctx_t *ctx = (pcmon_ctx_t *)user;
    if (!ctx) return;

    pcmon_packet_t pkt;
    if (!pcmon_proto_decode(data, len, &pkt)) {
        return;
    }

    taskENTER_CRITICAL();
    ctx->latest = pkt;
    ctx->last_rx_us = bsp_timer_get_us64();
    ctx->rx_count++;
    ctx->dirty = true;
    taskEXIT_CRITICAL();
}

static lv_obj_t *pm_make_card(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *c = lv_obj_create(parent);
    lv_obj_set_pos(c, x, y);
    lv_obj_set_size(c, w, h);
    lv_obj_set_style_bg_color(c, lv_color_hex(PM_BG_CARD), 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(c, lv_color_hex(PM_BORDER), 0);
    lv_obj_set_style_border_width(c, s_pm_scale, 0);
    lv_obj_set_style_radius(c, 10 * s_pm_scale, 0);
    lv_obj_set_style_pad_all(c, 10 * s_pm_scale, 0);
    lv_obj_clear_flag(c, LV_OBJ_FLAG_SCROLLABLE);
    return c;
}

static lv_obj_t *pm_make_bar(lv_obj_t *parent, int x, int y, int w, int h, uint32_t color_hex)
{
    lv_obj_t *bar = lv_bar_create(parent);
    lv_obj_set_pos(bar, x, y);
    lv_obj_set_size(bar, w, h);
    lv_bar_set_range(bar, 0, 100);
    lv_bar_set_value(bar, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(bar, lv_color_hex(0x0F1724U), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(bar, 4 * s_pm_scale, LV_PART_MAIN);
    lv_obj_set_style_bg_color(bar, lv_color_hex(color_hex), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(bar, 4 * s_pm_scale, LV_PART_INDICATOR);
    return bar;
}

static void pm_apply_view_visibility(pcmon_ctx_t *ctx)
{
    bool conn = ctx->connected_ui;
    if (conn) {
        lv_obj_add_flag(ctx->wait_card, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_clear_flag(ctx->wait_card, LV_OBJ_FLAG_HIDDEN);
    }

    lv_obj_t *views[PM_VIEW_COUNT] = { ctx->v0_cont, ctx->v1_cont, ctx->v2_cont };
    for (int i = 0; i < PM_VIEW_COUNT; i++) {
        if (conn && ctx->view == i) {
            lv_obj_clear_flag(views[i], LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(views[i], LV_OBJ_FLAG_HIDDEN);
        }
        bool active = (ctx->view == i);
        lv_obj_set_style_bg_color(ctx->view_pills[i],
                                  lv_color_hex(active ? PM_CYAN : PM_BG_CARD2), 0);
        lv_obj_t *lbl = lv_obj_get_child(ctx->view_pills[i], 0);
        if (lbl) {
            lv_obj_set_style_text_color(lbl,
                                        lv_color_hex(active ? 0x0A101AU : PM_TEXT_SEC), 0);
        }
    }
}

static void pm_build_ui(pcmon_ctx_t *ctx)
{
    ui_host_set_landscape(ctx->landscape);

    ctx->root = lv_screen_active();
    lv_obj_clean(ctx->root);
    lv_obj_set_style_bg_color(ctx->root, lv_color_hex(PM_BG_MAIN), 0);
    lv_obj_set_style_bg_opa(ctx->root, LV_OPA_COVER, 0);
    lv_obj_clear_flag(ctx->root, LV_OBJ_FLAG_SCROLLABLE);

    uint32_t phys_w = DISP_SAFE_WIDTH, phys_h = DISP_SAFE_HEIGHT;
    bsp_disp_get_safe_size(&phys_w, &phys_h);
    const int sc = (phys_w >= 640U) ? 2 : 1;
    s_pm_scale = sc;

    static const char *const kViewNames[PM_VIEW_COUNT] = { "总览仪表", "实时曲线", "桌面大字" };

    if (ctx->landscape) {
        /* ==================== LANDSCAPE SENSOR BAR (640x360 & 1280x800) ==================== */
        const int W = (int)phys_h;
        const int H = (int)phys_w;
        const int pad = 12 * sc;
        const int gap = 8 * sc;
        const int body_y = 48 * sc;
        const int body_h = H - body_y - 26 * sc;
        const int col_w = (W - 2 * pad - gap) / 2;
        const int in_w = col_w - 24 * sc;
        const int top_h = (body_h - 4 * sc - gap - 6 * sc) / 2;
        const int btm_h = body_h - 4 * sc - top_h - gap - 6 * sc;
        const int y_btm = 4 * sc + top_h + gap;

        lv_obj_t *hdr = lv_obj_create(ctx->root);
        lv_obj_set_pos(hdr, 0, 0);
        lv_obj_set_size(hdr, W, 44 * sc);
        lv_obj_set_style_bg_color(hdr, lv_color_hex(0x111A2BU), 0);
        lv_obj_set_style_border_width(hdr, 0, 0);
        lv_obj_set_style_radius(hdr, 0, 0);
        lv_obj_set_style_pad_all(hdr, 0, 0);
        lv_obj_clear_flag(hdr, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *title = lv_label_create(hdr);
        lv_label_set_text(title, "PC 性能监控");
        lv_obj_set_style_text_font(title, pm_font_title(16), 0);
        lv_obj_set_style_text_color(title, lv_color_hex(PM_TEXT_PRI), 0);
        lv_obj_set_pos(title, pad, 4 * sc);

        ctx->hdr_host = lv_label_create(hdr);
        lv_label_set_text(ctx->hdr_host, "UDP 192.168.7.1:9001");
        lv_obj_set_style_text_font(ctx->hdr_host, pm_font_body(11), 0);
        lv_obj_set_style_text_color(ctx->hdr_host, lv_color_hex(PM_TEXT_SEC), 0);
        lv_obj_set_pos(ctx->hdr_host, pad, 25 * sc);

        for (int i = 0; i < PM_VIEW_COUNT; i++) {
            lv_obj_t *pill = lv_obj_create(hdr);
            lv_obj_set_pos(pill, 236 * sc + i * 96 * sc, 8 * sc);
            lv_obj_set_size(pill, 88 * sc, 28 * sc);
            lv_obj_set_style_radius(pill, 6 * sc, 0);
            lv_obj_set_style_border_width(pill, 0, 0);
            lv_obj_set_style_pad_all(pill, 0, 0);
            lv_obj_clear_flag(pill, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_t *lbl = lv_label_create(pill);
            lv_label_set_text(lbl, kViewNames[i]);
            lv_obj_set_style_text_font(lbl, pm_font_body(12), 0);
            lv_obj_center(lbl);
            ctx->view_pills[i] = pill;
        }

        ctx->hdr_status = lv_label_create(hdr);
        lv_label_set_text(ctx->hdr_status, ctx->connected_ui ? "横屏 · 在线" : "等待连接");
        lv_obj_set_style_text_font(ctx->hdr_status, pm_font_body(12), 0);
        lv_obj_set_style_text_color(ctx->hdr_status,
                                    lv_color_hex(ctx->connected_ui ? PM_GREEN : PM_AMBER), 0);
        lv_obj_align(ctx->hdr_status, LV_ALIGN_RIGHT_MID, -pad, 0);

        /* Waiting card (landscape) */
        const int wait_h = body_h - 18 * sc;
        ctx->wait_card = pm_make_card(ctx->root, 16 * sc, 56 * sc, W - 32 * sc, wait_h);
        lv_obj_t *wt = lv_label_create(ctx->wait_card);
        char wt_buf[96];
        snprintf(wt_buf, sizeof(wt_buf), "等待电脑端性能遥测（横屏 %d×%d 模式）", W, H);
        lv_label_set_text(wt, wt_buf);
        lv_obj_set_style_text_font(wt, pm_font_title(20), 0);
        lv_obj_set_style_text_color(wt, lv_color_hex(PM_CYAN), 0);
        lv_obj_set_pos(wt, 10 * sc, 16 * sc);

        lv_obj_t *wg = lv_label_create(ctx->wait_card);
        char wg_buf[384];
        snprintf(wg_buf, sizeof(wg_buf),
            "1. 本应用已自动切换为免驱 USB RNDIS 网络 (192.168.7.1 : 9001)\n"
            "2. 在电脑打开「ArkEPass 全能桌面工具箱」→「性能监控/隧道」→ 点击启动推送\n"
            "3. 随时按 KEY3 可自由切换 横屏 (%d×%d) / 竖屏 (%d×%d)，退出自动恢复原 USB 模式",
            W, H, H, W);
        lv_label_set_text(wg, wg_buf);
        lv_label_set_long_mode(wg, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(wg, W - 76 * sc);
        lv_obj_set_style_text_font(wg, pm_font_body(14), 0);
        lv_obj_set_style_text_color(wg, lv_color_hex(PM_TEXT_PRI), 0);
        lv_obj_set_style_text_line_space(wg, 8 * sc, 0);
        lv_obj_set_pos(wg, 10 * sc, 62 * sc);

        ctx->wait_net_lbl = lv_label_create(ctx->wait_card);
        lv_label_set_text(ctx->wait_net_lbl, "USB 状态：正在初始化 RNDIS...");
        lv_obj_set_style_text_font(ctx->wait_net_lbl, pm_font_body(13), 0);
        lv_obj_set_style_text_color(ctx->wait_net_lbl, lv_color_hex(PM_AMBER), 0);
        lv_obj_set_pos(ctx->wait_net_lbl, 10 * sc, wait_h - 64 * sc);

        /* View 0: 2x2 Widescreen Cards */
        ctx->v0_cont = lv_obj_create(ctx->root);
        lv_obj_set_pos(ctx->v0_cont, 0, body_y);
        lv_obj_set_size(ctx->v0_cont, W, body_h);
        lv_obj_set_style_bg_opa(ctx->v0_cont, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(ctx->v0_cont, 0, 0);
        lv_obj_set_style_pad_all(ctx->v0_cont, 0, 0);
        lv_obj_clear_flag(ctx->v0_cont, LV_OBJ_FLAG_SCROLLABLE);

        /* Top-Left: CPU */
        lv_obj_t *c_cpu = pm_make_card(ctx->v0_cont, pad, 4 * sc, col_w, top_h);
        lv_obj_t *ct = lv_label_create(c_cpu);
        lv_label_set_text(ct, "CPU 处理器");
        lv_obj_set_style_text_font(ct, pm_font_body(13), 0);
        lv_obj_set_style_text_color(ct, lv_color_hex(PM_TEXT_SEC), 0);
        lv_obj_set_pos(ct, 2 * sc, 0);

        ctx->cpu_val_lbl = lv_label_create(c_cpu);
        lv_label_set_text(ctx->cpu_val_lbl, "0.0%");
        lv_obj_set_style_text_font(ctx->cpu_val_lbl, pm_font_title(34), 0);
        lv_obj_set_style_text_color(ctx->cpu_val_lbl, lv_color_hex(PM_CYAN), 0);
        lv_obj_set_pos(ctx->cpu_val_lbl, 2 * sc, 26 * sc);

        ctx->cpu_sub_lbl = lv_label_create(c_cpu);
        lv_label_set_text(ctx->cpu_sub_lbl, "-- MHz\n-- °C");
        lv_obj_set_style_text_font(ctx->cpu_sub_lbl, pm_font_body(13), 0);
        lv_obj_set_style_text_color(ctx->cpu_sub_lbl, lv_color_hex(PM_TEXT_PRI), 0);
        lv_obj_set_style_text_align(ctx->cpu_sub_lbl, LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_align(ctx->cpu_sub_lbl, LV_ALIGN_TOP_RIGHT, -2 * sc, 24 * sc);

        ctx->cpu_bar = pm_make_bar(c_cpu, 2 * sc, top_h - 40 * sc, in_w, 14 * sc, PM_CYAN);

        /* Top-Right: GPU */
        lv_obj_t *c_gpu = pm_make_card(ctx->v0_cont, pad + col_w + gap, 4 * sc, col_w, top_h);
        ctx->gpu_name_lbl = lv_label_create(c_gpu);
        lv_label_set_text(ctx->gpu_name_lbl, "GPU 显卡");
        lv_obj_set_width(ctx->gpu_name_lbl, in_w);
        lv_label_set_long_mode(ctx->gpu_name_lbl, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_font(ctx->gpu_name_lbl, pm_font_body(13), 0);
        lv_obj_set_style_text_color(ctx->gpu_name_lbl, lv_color_hex(PM_TEXT_SEC), 0);
        lv_obj_set_pos(ctx->gpu_name_lbl, 2 * sc, 0);

        ctx->gpu_val_lbl = lv_label_create(c_gpu);
        lv_label_set_text(ctx->gpu_val_lbl, "0.0%");
        lv_obj_set_style_text_font(ctx->gpu_val_lbl, pm_font_title(34), 0);
        lv_obj_set_style_text_color(ctx->gpu_val_lbl, lv_color_hex(PM_AMBER), 0);
        lv_obj_set_pos(ctx->gpu_val_lbl, 2 * sc, 26 * sc);

        ctx->gpu_sub_lbl = lv_label_create(c_gpu);
        lv_label_set_text(ctx->gpu_sub_lbl, "显存 -- / -- MB\n温度 -- °C  功耗 -- W");
        lv_obj_set_style_text_font(ctx->gpu_sub_lbl, pm_font_body(12), 0);
        lv_obj_set_style_text_color(ctx->gpu_sub_lbl, lv_color_hex(PM_TEXT_PRI), 0);
        lv_obj_set_style_text_align(ctx->gpu_sub_lbl, LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_align(ctx->gpu_sub_lbl, LV_ALIGN_TOP_RIGHT, -2 * sc, 24 * sc);

        ctx->gpu_bar = pm_make_bar(c_gpu, 2 * sc, top_h - 40 * sc, in_w, 14 * sc, PM_AMBER);

        /* Bottom-Left: RAM + Host Uptime */
        lv_obj_t *c_ram = pm_make_card(ctx->v0_cont, pad, y_btm, col_w, btm_h);
        lv_obj_t *rt = lv_label_create(c_ram);
        lv_label_set_text(rt, "RAM 内存");
        lv_obj_set_style_text_font(rt, pm_font_body(13), 0);
        lv_obj_set_style_text_color(rt, lv_color_hex(PM_TEXT_SEC), 0);
        lv_obj_set_pos(rt, 2 * sc, 0);

        ctx->ram_val_lbl = lv_label_create(c_ram);
        lv_label_set_text(ctx->ram_val_lbl, "0.0 / 0.0 GB (0%)");
        lv_obj_set_style_text_font(ctx->ram_val_lbl, pm_font_title(20), 0);
        lv_obj_set_style_text_color(ctx->ram_val_lbl, lv_color_hex(PM_GREEN), 0);
        lv_obj_set_pos(ctx->ram_val_lbl, 2 * sc, 26 * sc);

        ctx->ram_bar = pm_make_bar(c_ram, 2 * sc, (sc > 1) ? 148 : 62, in_w, 14 * sc, PM_GREEN);

        ctx->clock_lbl = lv_label_create(c_ram);
        lv_label_set_text(ctx->clock_lbl, "主机 --:--:--  |  已开机 --");
        lv_obj_set_style_text_font(ctx->clock_lbl, pm_font_body(12), 0);
        lv_obj_set_style_text_color(ctx->clock_lbl, lv_color_hex(PM_TEXT_SEC), 0);
        lv_obj_set_pos(ctx->clock_lbl, 2 * sc, btm_h - 40 * sc);

        /* Bottom-Right: Network + Disk side by side */
        lv_obj_t *c_io = pm_make_card(ctx->v0_cont, pad + col_w + gap, y_btm, col_w, btm_h);
        lv_obj_t *nt = lv_label_create(c_io);
        lv_label_set_text(nt, "网络吞吐");
        lv_obj_set_style_text_font(nt, pm_font_body(13), 0);
        lv_obj_set_style_text_color(nt, lv_color_hex(PM_CYAN), 0);
        lv_obj_set_pos(nt, 2 * sc, 2 * sc);

        ctx->net_val_lbl = lv_label_create(c_io);
        lv_label_set_text(ctx->net_val_lbl, "下 0 KB/s\n上 0 KB/s");
        lv_obj_set_style_text_font(ctx->net_val_lbl, pm_font_body(16), 0);
        lv_obj_set_style_text_color(ctx->net_val_lbl, lv_color_hex(PM_TEXT_PRI), 0);
        lv_obj_set_style_text_line_space(ctx->net_val_lbl, 10 * sc, 0);
        lv_obj_set_pos(ctx->net_val_lbl, 2 * sc, 32 * sc);

        const int io_col2_x = (col_w / 2) - 4 * sc;
        lv_obj_t *dt = lv_label_create(c_io);
        lv_label_set_text(dt, "磁盘读写");
        lv_obj_set_style_text_font(dt, pm_font_body(13), 0);
        lv_obj_set_style_text_color(dt, lv_color_hex(PM_AMBER), 0);
        lv_obj_set_pos(dt, io_col2_x, 2 * sc);

        ctx->disk_val_lbl = lv_label_create(c_io);
        lv_label_set_text(ctx->disk_val_lbl, "R 0 KB/s\nW 0 KB/s");
        lv_obj_set_style_text_font(ctx->disk_val_lbl, pm_font_body(16), 0);
        lv_obj_set_style_text_color(ctx->disk_val_lbl, lv_color_hex(PM_TEXT_PRI), 0);
        lv_obj_set_style_text_line_space(ctx->disk_val_lbl, 10 * sc, 0);
        lv_obj_set_pos(ctx->disk_val_lbl, io_col2_x, 32 * sc);

        /* View 1: Widescreen Chart */
        ctx->v1_cont = lv_obj_create(ctx->root);
        lv_obj_set_pos(ctx->v1_cont, 0, body_y);
        lv_obj_set_size(ctx->v1_cont, W, body_h);
        lv_obj_set_style_bg_opa(ctx->v1_cont, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(ctx->v1_cont, 0, 0);
        lv_obj_set_style_pad_all(ctx->v1_cont, 0, 0);
        lv_obj_clear_flag(ctx->v1_cont, LV_OBJ_FLAG_SCROLLABLE);

        const int ch_h = body_h - 12 * sc;
        const int w_ch = (W * 68) / 100 - 1;
        lv_obj_t *c_ch = pm_make_card(ctx->v1_cont, pad, 4 * sc, w_ch, ch_h);
        lv_obj_t *ch_t = lv_label_create(c_ch);
        lv_label_set_text(ch_t, "负载趋势 (60 采样 · 青=CPU / 橙=GPU)");
        lv_obj_set_style_text_font(ch_t, pm_font_body(13), 0);
        lv_obj_set_style_text_color(ch_t, lv_color_hex(PM_TEXT_SEC), 0);
        lv_obj_set_pos(ch_t, 0, 0);

        ctx->chart = lv_chart_create(c_ch);
        lv_obj_set_pos(ctx->chart, 0, 26 * sc);
        lv_obj_set_size(ctx->chart, w_ch - 22 * sc, ch_h - 50 * sc);
        lv_chart_set_type(ctx->chart, LV_CHART_TYPE_LINE);
        lv_chart_set_point_count(ctx->chart, PM_CHART_PTS);
        lv_chart_set_range(ctx->chart, LV_CHART_AXIS_PRIMARY_Y, 0, 100);
        lv_chart_set_div_line_count(ctx->chart, 5, 8);
        lv_obj_set_style_bg_color(ctx->chart, lv_color_hex(0x0A101AU), 0);
        lv_obj_set_style_border_color(ctx->chart, lv_color_hex(PM_BORDER), 0);
        lv_obj_set_style_line_color(ctx->chart, lv_color_hex(0x1E2D42U), LV_PART_MAIN);
        lv_obj_set_style_size(ctx->chart, 0, 0, LV_PART_INDICATOR);
        lv_obj_set_style_line_width(ctx->chart, 2 * sc, LV_PART_ITEMS);
        ctx->ser_cpu = lv_chart_add_series(ctx->chart, lv_color_hex(PM_CYAN), LV_CHART_AXIS_PRIMARY_Y);
        ctx->ser_gpu = lv_chart_add_series(ctx->chart, lv_color_hex(PM_AMBER), LV_CHART_AXIS_PRIMARY_Y);

        const int x_cs = pad + w_ch + gap;
        const int w_cs = W - pad - x_cs;
        lv_obj_t *c_cs = pm_make_card(ctx->v1_cont, x_cs, 4 * sc, w_cs, ch_h);
        ctx->chart_stat_lbl = lv_label_create(c_cs);
        lv_label_set_long_mode(ctx->chart_stat_lbl, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(ctx->chart_stat_lbl, w_cs - 22 * sc);
        lv_label_set_text(ctx->chart_stat_lbl, "CPU\n当前 0.0%\n峰值 0.0%\n\nGPU\n当前 0.0%\n峰值 0.0%");
        lv_obj_set_style_text_font(ctx->chart_stat_lbl, pm_font_body(14), 0);
        lv_obj_set_style_text_color(ctx->chart_stat_lbl, lv_color_hex(PM_TEXT_PRI), 0);
        lv_obj_set_style_text_line_space(ctx->chart_stat_lbl, 6 * sc, 0);
        lv_obj_set_pos(ctx->chart_stat_lbl, 2 * sc, 6 * sc);

        /* View 2: 3-Column Widescreen Big-Digit Desk Mode */
        ctx->v2_cont = lv_obj_create(ctx->root);
        lv_obj_set_pos(ctx->v2_cont, 0, body_y);
        lv_obj_set_size(ctx->v2_cont, W, body_h);
        lv_obj_set_style_bg_opa(ctx->v2_cont, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(ctx->v2_cont, 0, 0);
        lv_obj_set_style_pad_all(ctx->v2_cont, 0, 0);
        lv_obj_clear_flag(ctx->v2_cont, LV_OBJ_FLAG_SCROLLABLE);

        const int bgap = 11 * sc;
        const int bw = (W - 2 * pad - 2 * bgap) / 3;
        const int bh = body_h - 16 * sc;
        lv_obj_t *b_cpu = pm_make_card(ctx->v2_cont, pad, 6 * sc, bw, bh);
        lv_obj_t *bt1 = lv_label_create(b_cpu);
        lv_label_set_text(bt1, "CPU");
        lv_obj_set_style_text_font(bt1, pm_font_title(20), 0);
        lv_obj_set_style_text_color(bt1, lv_color_hex(PM_TEXT_SEC), 0);
        lv_obj_set_pos(bt1, 4 * sc, 6 * sc);
        ctx->big_cpu_lbl = lv_label_create(b_cpu);
        lv_label_set_text(ctx->big_cpu_lbl, "0%");
        lv_obj_set_style_text_font(ctx->big_cpu_lbl, pm_font_title(44), 0);
        lv_obj_set_style_text_color(ctx->big_cpu_lbl, lv_color_hex(PM_CYAN), 0);
        lv_obj_align(ctx->big_cpu_lbl, LV_ALIGN_CENTER, 0, -4 * sc);
        ctx->big_cpu_temp = lv_label_create(b_cpu);
        lv_label_set_text(ctx->big_cpu_temp, "-- °C");
        lv_obj_set_style_text_font(ctx->big_cpu_temp, pm_font_title(22), 0);
        lv_obj_set_style_text_color(ctx->big_cpu_temp, lv_color_hex(PM_TEXT_PRI), 0);
        lv_obj_align(ctx->big_cpu_temp, LV_ALIGN_BOTTOM_LEFT, 4 * sc, -8 * sc);

        lv_obj_t *b_gpu = pm_make_card(ctx->v2_cont, pad + bw + bgap, 6 * sc, bw, bh);
        lv_obj_t *bt2 = lv_label_create(b_gpu);
        lv_label_set_text(bt2, "GPU");
        lv_obj_set_style_text_font(bt2, pm_font_title(20), 0);
        lv_obj_set_style_text_color(bt2, lv_color_hex(PM_TEXT_SEC), 0);
        lv_obj_set_pos(bt2, 4 * sc, 6 * sc);
        ctx->big_gpu_lbl = lv_label_create(b_gpu);
        lv_label_set_text(ctx->big_gpu_lbl, "0%");
        lv_obj_set_style_text_font(ctx->big_gpu_lbl, pm_font_title(44), 0);
        lv_obj_set_style_text_color(ctx->big_gpu_lbl, lv_color_hex(PM_AMBER), 0);
        lv_obj_align(ctx->big_gpu_lbl, LV_ALIGN_CENTER, 0, -4 * sc);
        ctx->big_gpu_temp = lv_label_create(b_gpu);
        lv_label_set_text(ctx->big_gpu_temp, "-- °C");
        lv_obj_set_style_text_font(ctx->big_gpu_temp, pm_font_title(22), 0);
        lv_obj_set_style_text_color(ctx->big_gpu_temp, lv_color_hex(PM_TEXT_PRI), 0);
        lv_obj_align(ctx->big_gpu_temp, LV_ALIGN_BOTTOM_LEFT, 4 * sc, -8 * sc);

        lv_obj_t *b_ram = pm_make_card(ctx->v2_cont, pad + 2 * (bw + bgap), 6 * sc, bw, bh);
        ctx->big_ram_lbl = lv_label_create(b_ram);
        lv_label_set_text(ctx->big_ram_lbl, "RAM\n0%\n0.0 / 0.0 GB");
        lv_obj_set_style_text_font(ctx->big_ram_lbl, pm_font_title(24), 0);
        lv_obj_set_style_text_color(ctx->big_ram_lbl, lv_color_hex(PM_GREEN), 0);
        lv_obj_set_pos(ctx->big_ram_lbl, 4 * sc, 8 * sc);
        ctx->big_net_lbl = lv_label_create(b_ram);
        lv_label_set_text(ctx->big_net_lbl, "下 0 KB/s\n上 0 KB/s");
        lv_obj_set_style_text_font(ctx->big_net_lbl, pm_font_body(16), 0);
        lv_obj_set_style_text_color(ctx->big_net_lbl, lv_color_hex(PM_TEXT_PRI), 0);
        lv_obj_set_style_text_line_space(ctx->big_net_lbl, 6 * sc, 0);
        lv_obj_align(ctx->big_net_lbl, LV_ALIGN_BOTTOM_LEFT, 4 * sc, -8 * sc);

        lv_obj_t *ftr = lv_label_create(ctx->root);
        lv_label_set_text(ftr, "KEY1/2 切视图  ·  KEY3 切换竖屏  ·  KEY4 退出");
        lv_obj_set_style_text_font(ftr, pm_font_body(12), 0);
        lv_obj_set_style_text_color(ftr, lv_color_hex(PM_TEXT_MUTED), 0);
        lv_obj_align(ftr, LV_ALIGN_BOTTOM_MID, 0, -6 * sc);
    } else {
        /* ==================== PORTRAIT LAYOUT (360x640 & 800x1280) ==================== */
        const int W = (int)phys_w;
        const int H = (int)phys_h;
        const int pad = (sc > 1) ? 28 : 12;
        const int cw = W - 2 * pad;
        const int in_w = cw - 24 * sc;
        const int half_w = (cw - 8 * sc) / 2;
        const int pill_gap = 6 * sc;
        const int pill_w = (cw - 2 * pill_gap) / 3;
        const int body_y = 100 * sc;
        const int body_h = H - body_y - 46 * sc;

        lv_obj_t *hdr = lv_obj_create(ctx->root);
        lv_obj_set_pos(hdr, 0, 0);
        lv_obj_set_size(hdr, W, 56 * sc);
        lv_obj_set_style_bg_color(hdr, lv_color_hex(0x111A2BU), 0);
        lv_obj_set_style_border_width(hdr, 0, 0);
        lv_obj_set_style_radius(hdr, 0, 0);
        lv_obj_set_style_pad_all(hdr, 0, 0);
        lv_obj_clear_flag(hdr, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *title = lv_label_create(hdr);
        lv_label_set_text(title, "PC 性能监控");
        lv_obj_set_style_text_font(title, pm_font_title(18), 0);
        lv_obj_set_style_text_color(title, lv_color_hex(PM_TEXT_PRI), 0);
        lv_obj_set_pos(title, pad + 2 * sc, 10 * sc);

        ctx->hdr_host = lv_label_create(hdr);
        lv_label_set_text(ctx->hdr_host, "UDP 192.168.7.1:9001");
        lv_obj_set_style_text_font(ctx->hdr_host, pm_font_body(12), 0);
        lv_obj_set_style_text_color(ctx->hdr_host, lv_color_hex(PM_TEXT_SEC), 0);
        lv_obj_set_pos(ctx->hdr_host, pad + 2 * sc, 34 * sc);

        ctx->hdr_status = lv_label_create(hdr);
        lv_label_set_text(ctx->hdr_status, ctx->connected_ui ? "竖屏 · 在线" : "等待连接");
        lv_obj_set_style_text_font(ctx->hdr_status, pm_font_body(12), 0);
        lv_obj_set_style_text_color(ctx->hdr_status,
                                    lv_color_hex(ctx->connected_ui ? PM_GREEN : PM_AMBER), 0);
        lv_obj_align(ctx->hdr_status, LV_ALIGN_RIGHT_MID, -(pad + 2 * sc), 0);

        for (int i = 0; i < PM_VIEW_COUNT; i++) {
            lv_obj_t *pill = lv_obj_create(ctx->root);
            lv_obj_set_pos(pill, pad + i * (pill_w + pill_gap), 64 * sc);
            lv_obj_set_size(pill, pill_w, 28 * sc);
            lv_obj_set_style_radius(pill, 6 * sc, 0);
            lv_obj_set_style_border_width(pill, 0, 0);
            lv_obj_set_style_pad_all(pill, 0, 0);
            lv_obj_clear_flag(pill, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_t *lbl = lv_label_create(pill);
            lv_label_set_text(lbl, kViewNames[i]);
            lv_obj_set_style_text_font(lbl, pm_font_body(13), 0);
            lv_obj_center(lbl);
            ctx->view_pills[i] = pill;
        }

        ctx->wait_card = pm_make_card(ctx->root, pad, 112 * sc, cw, 390 * sc);
        lv_obj_t *wt = lv_label_create(ctx->wait_card);
        lv_label_set_text(wt, "等待电脑端性能遥测");
        lv_obj_set_style_text_font(wt, pm_font_title(20), 0);
        lv_obj_set_style_text_color(wt, lv_color_hex(PM_CYAN), 0);
        lv_obj_set_pos(wt, 10 * sc, 26 * sc);

        lv_obj_t *wg = lv_label_create(ctx->wait_card);
        lv_label_set_text(wg,
            "1. 本应用已自动切为免驱 USB RNDIS 网络\n"
            "2. 在电脑打开「ArkEPass 桌面工具箱」\n"
            "3. 切到「性能监控/隧道」页点击启动推送\n"
            "4. 按 KEY3 可随时切换 横屏 / 竖屏\n\n"
            "退出本应用后将自动恢复原 USB 模式");
        lv_label_set_long_mode(wg, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(wg, cw - 40 * sc);
        lv_obj_set_style_text_font(wg, pm_font_body(14), 0);
        lv_obj_set_style_text_color(wg, lv_color_hex(PM_TEXT_PRI), 0);
        lv_obj_set_style_text_line_space(wg, 6 * sc, 0);
        lv_obj_set_pos(wg, 10 * sc, 72 * sc);

        ctx->wait_net_lbl = lv_label_create(ctx->wait_card);
        lv_label_set_text(ctx->wait_net_lbl, "USB 状态：正在初始化 RNDIS...");
        lv_label_set_long_mode(ctx->wait_net_lbl, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(ctx->wait_net_lbl, cw - 40 * sc);
        lv_obj_set_style_text_font(ctx->wait_net_lbl, pm_font_body(13), 0);
        lv_obj_set_style_text_color(ctx->wait_net_lbl, lv_color_hex(PM_AMBER), 0);
        lv_obj_set_pos(ctx->wait_net_lbl, 10 * sc, 290 * sc);

        ctx->v0_cont = lv_obj_create(ctx->root);
        lv_obj_set_pos(ctx->v0_cont, 0, body_y);
        lv_obj_set_size(ctx->v0_cont, W, body_h);
        lv_obj_set_style_bg_opa(ctx->v0_cont, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(ctx->v0_cont, 0, 0);
        lv_obj_set_style_pad_all(ctx->v0_cont, 0, 0);
        lv_obj_clear_flag(ctx->v0_cont, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *c_cpu = pm_make_card(ctx->v0_cont, pad, 4 * sc, cw, 114 * sc);
        lv_obj_t *cpu_t = lv_label_create(c_cpu);
        lv_label_set_text(cpu_t, "CPU 处理器");
        lv_obj_set_style_text_font(cpu_t, pm_font_body(13), 0);
        lv_obj_set_style_text_color(cpu_t, lv_color_hex(PM_TEXT_SEC), 0);
        lv_obj_set_pos(cpu_t, 2 * sc, 0);
        ctx->cpu_val_lbl = lv_label_create(c_cpu);
        lv_label_set_text(ctx->cpu_val_lbl, "0.0%");
        lv_obj_set_style_text_font(ctx->cpu_val_lbl, pm_font_title(28), 0);
        lv_obj_set_style_text_color(ctx->cpu_val_lbl, lv_color_hex(PM_CYAN), 0);
        lv_obj_set_pos(ctx->cpu_val_lbl, 2 * sc, 24 * sc);
        ctx->cpu_sub_lbl = lv_label_create(c_cpu);
        lv_label_set_text(ctx->cpu_sub_lbl, "-- MHz  |  -- °C");
        lv_obj_set_style_text_font(ctx->cpu_sub_lbl, pm_font_body(13), 0);
        lv_obj_set_style_text_color(ctx->cpu_sub_lbl, lv_color_hex(PM_TEXT_PRI), 0);
        lv_obj_align(ctx->cpu_sub_lbl, LV_ALIGN_TOP_RIGHT, -2 * sc, 34 * sc);
        ctx->cpu_bar = pm_make_bar(c_cpu, 2 * sc, 74 * sc, in_w, 14 * sc, PM_CYAN);

        lv_obj_t *c_gpu = pm_make_card(ctx->v0_cont, pad, 126 * sc, cw, 128 * sc);
        ctx->gpu_name_lbl = lv_label_create(c_gpu);
        lv_label_set_text(ctx->gpu_name_lbl, "GPU 显卡");
        lv_obj_set_width(ctx->gpu_name_lbl, in_w);
        lv_label_set_long_mode(ctx->gpu_name_lbl, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_font(ctx->gpu_name_lbl, pm_font_body(13), 0);
        lv_obj_set_style_text_color(ctx->gpu_name_lbl, lv_color_hex(PM_TEXT_SEC), 0);
        lv_obj_set_pos(ctx->gpu_name_lbl, 2 * sc, 0);
        ctx->gpu_val_lbl = lv_label_create(c_gpu);
        lv_label_set_text(ctx->gpu_val_lbl, "0.0%");
        lv_obj_set_style_text_font(ctx->gpu_val_lbl, pm_font_title(28), 0);
        lv_obj_set_style_text_color(ctx->gpu_val_lbl, lv_color_hex(PM_AMBER), 0);
        lv_obj_set_pos(ctx->gpu_val_lbl, 2 * sc, 24 * sc);
        ctx->gpu_sub_lbl = lv_label_create(c_gpu);
        lv_label_set_text(ctx->gpu_sub_lbl, "显存 -- / -- MB\n温度 -- °C  功耗 -- W");
        lv_obj_set_style_text_font(ctx->gpu_sub_lbl, pm_font_body(12), 0);
        lv_obj_set_style_text_color(ctx->gpu_sub_lbl, lv_color_hex(PM_TEXT_PRI), 0);
        lv_obj_set_style_text_align(ctx->gpu_sub_lbl, LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_align(ctx->gpu_sub_lbl, LV_ALIGN_TOP_RIGHT, -2 * sc, 24 * sc);
        ctx->gpu_bar = pm_make_bar(c_gpu, 2 * sc, 86 * sc, in_w, 14 * sc, PM_AMBER);

        lv_obj_t *c_ram = pm_make_card(ctx->v0_cont, pad, 262 * sc, cw, 88 * sc);
        lv_obj_t *ram_t = lv_label_create(c_ram);
        lv_label_set_text(ram_t, "RAM 内存");
        lv_obj_set_style_text_font(ram_t, pm_font_body(13), 0);
        lv_obj_set_style_text_color(ram_t, lv_color_hex(PM_TEXT_SEC), 0);
        lv_obj_set_pos(ram_t, 2 * sc, 0);
        ctx->ram_val_lbl = lv_label_create(c_ram);
        lv_label_set_text(ctx->ram_val_lbl, "0.0 / 0.0 GB (0%)");
        lv_obj_set_style_text_font(ctx->ram_val_lbl, pm_font_body(15), 0);
        lv_obj_set_style_text_color(ctx->ram_val_lbl, lv_color_hex(PM_GREEN), 0);
        lv_obj_align(ctx->ram_val_lbl, LV_ALIGN_TOP_RIGHT, -2 * sc, 0);
        ctx->ram_bar = pm_make_bar(c_ram, 2 * sc, 42 * sc, in_w, 14 * sc, PM_GREEN);

        lv_obj_t *c_net = pm_make_card(ctx->v0_cont, pad, 358 * sc, half_w, 90 * sc);
        lv_obj_t *net_t = lv_label_create(c_net);
        lv_label_set_text(net_t, "网络吞吐");
        lv_obj_set_style_text_font(net_t, pm_font_body(12), 0);
        lv_obj_set_style_text_color(net_t, lv_color_hex(PM_TEXT_SEC), 0);
        lv_obj_set_pos(net_t, 0, 0);
        ctx->net_val_lbl = lv_label_create(c_net);
        lv_label_set_text(ctx->net_val_lbl, "下 0 KB/s\n上 0 KB/s");
        lv_obj_set_style_text_font(ctx->net_val_lbl, pm_font_body(14), 0);
        lv_obj_set_style_text_color(ctx->net_val_lbl, lv_color_hex(PM_TEXT_PRI), 0);
        lv_obj_set_style_text_line_space(ctx->net_val_lbl, 6 * sc, 0);
        lv_obj_set_pos(ctx->net_val_lbl, 0, 24 * sc);

        lv_obj_t *c_dsk = pm_make_card(ctx->v0_cont, pad + half_w + 8 * sc, 358 * sc, half_w, 90 * sc);
        lv_obj_t *dsk_t = lv_label_create(c_dsk);
        lv_label_set_text(dsk_t, "磁盘读写");
        lv_obj_set_style_text_font(dsk_t, pm_font_body(12), 0);
        lv_obj_set_style_text_color(dsk_t, lv_color_hex(PM_TEXT_SEC), 0);
        lv_obj_set_pos(dsk_t, 0, 0);
        ctx->disk_val_lbl = lv_label_create(c_dsk);
        lv_label_set_text(ctx->disk_val_lbl, "R 0 KB/s\nW 0 KB/s");
        lv_obj_set_style_text_font(ctx->disk_val_lbl, pm_font_body(14), 0);
        lv_obj_set_style_text_color(ctx->disk_val_lbl, lv_color_hex(PM_TEXT_PRI), 0);
        lv_obj_set_style_text_line_space(ctx->disk_val_lbl, 6 * sc, 0);
        lv_obj_set_pos(ctx->disk_val_lbl, 0, 24 * sc);

        ctx->clock_lbl = lv_label_create(ctx->v0_cont);
        lv_label_set_text(ctx->clock_lbl, "主机时间 --:--:--  |  已开机 --:--");
        lv_obj_set_style_text_font(ctx->clock_lbl, pm_font_body(12), 0);
        lv_obj_set_style_text_color(ctx->clock_lbl, lv_color_hex(PM_TEXT_MUTED), 0);
        lv_obj_set_pos(ctx->clock_lbl, pad + 4 * sc, 458 * sc);

        ctx->v1_cont = lv_obj_create(ctx->root);
        lv_obj_set_pos(ctx->v1_cont, 0, body_y);
        lv_obj_set_size(ctx->v1_cont, W, body_h);
        lv_obj_set_style_bg_opa(ctx->v1_cont, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(ctx->v1_cont, 0, 0);
        lv_obj_set_style_pad_all(ctx->v1_cont, 0, 0);
        lv_obj_clear_flag(ctx->v1_cont, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *c_ch = pm_make_card(ctx->v1_cont, pad, 8 * sc, cw, 340 * sc);
        lv_obj_t *ch_t = lv_label_create(c_ch);
        lv_label_set_text(ch_t, "负载趋势 (60 采样 · 青=CPU / 橙=GPU)");
        lv_obj_set_style_text_font(ch_t, pm_font_body(13), 0);
        lv_obj_set_style_text_color(ch_t, lv_color_hex(PM_TEXT_SEC), 0);
        lv_obj_set_pos(ch_t, 0, 0);

        ctx->chart = lv_chart_create(c_ch);
        lv_obj_set_pos(ctx->chart, 0, 28 * sc);
        lv_obj_set_size(ctx->chart, cw - 22 * sc, 286 * sc);
        lv_chart_set_type(ctx->chart, LV_CHART_TYPE_LINE);
        lv_chart_set_point_count(ctx->chart, PM_CHART_PTS);
        lv_chart_set_range(ctx->chart, LV_CHART_AXIS_PRIMARY_Y, 0, 100);
        lv_chart_set_div_line_count(ctx->chart, 5, 6);
        lv_obj_set_style_bg_color(ctx->chart, lv_color_hex(0x0A101AU), 0);
        lv_obj_set_style_border_color(ctx->chart, lv_color_hex(PM_BORDER), 0);
        lv_obj_set_style_line_color(ctx->chart, lv_color_hex(0x1E2D42U), LV_PART_MAIN);
        lv_obj_set_style_size(ctx->chart, 0, 0, LV_PART_INDICATOR);
        lv_obj_set_style_line_width(ctx->chart, 2 * sc, LV_PART_ITEMS);
        ctx->ser_cpu = lv_chart_add_series(ctx->chart, lv_color_hex(PM_CYAN), LV_CHART_AXIS_PRIMARY_Y);
        ctx->ser_gpu = lv_chart_add_series(ctx->chart, lv_color_hex(PM_AMBER), LV_CHART_AXIS_PRIMARY_Y);

        lv_obj_t *c_cs = pm_make_card(ctx->v1_cont, pad, 358 * sc, cw, 118 * sc);
        ctx->chart_stat_lbl = lv_label_create(c_cs);
        lv_label_set_text(ctx->chart_stat_lbl, "CPU 当前 0.0%  峰值 0.0%\nGPU 当前 0.0%  峰值 0.0%");
        lv_obj_set_style_text_font(ctx->chart_stat_lbl, pm_font_body(14), 0);
        lv_obj_set_style_text_color(ctx->chart_stat_lbl, lv_color_hex(PM_TEXT_PRI), 0);
        lv_obj_set_style_text_line_space(ctx->chart_stat_lbl, 8 * sc, 0);
        lv_obj_set_pos(ctx->chart_stat_lbl, 4 * sc, 4 * sc);

        ctx->v2_cont = lv_obj_create(ctx->root);
        lv_obj_set_pos(ctx->v2_cont, 0, body_y);
        lv_obj_set_size(ctx->v2_cont, W, body_h);
        lv_obj_set_style_bg_opa(ctx->v2_cont, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(ctx->v2_cont, 0, 0);
        lv_obj_set_style_pad_all(ctx->v2_cont, 0, 0);
        lv_obj_clear_flag(ctx->v2_cont, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *b_cpu = pm_make_card(ctx->v2_cont, pad, 8 * sc, cw, 146 * sc);
        lv_obj_t *bt1 = lv_label_create(b_cpu);
        lv_label_set_text(bt1, "CPU");
        lv_obj_set_style_text_font(bt1, pm_font_title(18), 0);
        lv_obj_set_style_text_color(bt1, lv_color_hex(PM_TEXT_SEC), 0);
        lv_obj_set_pos(bt1, 4 * sc, 4 * sc);
        ctx->big_cpu_temp = lv_label_create(b_cpu);
        lv_label_set_text(ctx->big_cpu_temp, "-- °C");
        lv_obj_set_style_text_font(ctx->big_cpu_temp, pm_font_title(22), 0);
        lv_obj_set_style_text_color(ctx->big_cpu_temp, lv_color_hex(PM_TEXT_PRI), 0);
        lv_obj_align(ctx->big_cpu_temp, LV_ALIGN_TOP_RIGHT, -4 * sc, 4 * sc);
        ctx->big_cpu_lbl = lv_label_create(b_cpu);
        lv_label_set_text(ctx->big_cpu_lbl, "0%");
        lv_obj_set_style_text_font(ctx->big_cpu_lbl, pm_font_title(44), 0);
        lv_obj_set_style_text_color(ctx->big_cpu_lbl, lv_color_hex(PM_CYAN), 0);
        lv_obj_align(ctx->big_cpu_lbl, LV_ALIGN_BOTTOM_LEFT, 4 * sc, -4 * sc);

        lv_obj_t *b_gpu = pm_make_card(ctx->v2_cont, pad, 164 * sc, cw, 146 * sc);
        lv_obj_t *bt2 = lv_label_create(b_gpu);
        lv_label_set_text(bt2, "GPU");
        lv_obj_set_style_text_font(bt2, pm_font_title(18), 0);
        lv_obj_set_style_text_color(bt2, lv_color_hex(PM_TEXT_SEC), 0);
        lv_obj_set_pos(bt2, 4 * sc, 4 * sc);
        ctx->big_gpu_temp = lv_label_create(b_gpu);
        lv_label_set_text(ctx->big_gpu_temp, "-- °C");
        lv_obj_set_style_text_font(ctx->big_gpu_temp, pm_font_title(22), 0);
        lv_obj_set_style_text_color(ctx->big_gpu_temp, lv_color_hex(PM_TEXT_PRI), 0);
        lv_obj_align(ctx->big_gpu_temp, LV_ALIGN_TOP_RIGHT, -4 * sc, 4 * sc);
        ctx->big_gpu_lbl = lv_label_create(b_gpu);
        lv_label_set_text(ctx->big_gpu_lbl, "0%");
        lv_obj_set_style_text_font(ctx->big_gpu_lbl, pm_font_title(44), 0);
        lv_obj_set_style_text_color(ctx->big_gpu_lbl, lv_color_hex(PM_AMBER), 0);
        lv_obj_align(ctx->big_gpu_lbl, LV_ALIGN_BOTTOM_LEFT, 4 * sc, -4 * sc);

        lv_obj_t *b_ram = pm_make_card(ctx->v2_cont, pad, 320 * sc, cw, 152 * sc);
        ctx->big_ram_lbl = lv_label_create(b_ram);
        lv_label_set_text(ctx->big_ram_lbl, "RAM 0%\n0.0 / 0.0 GB");
        lv_obj_set_style_text_font(ctx->big_ram_lbl, pm_font_title(24), 0);
        lv_obj_set_style_text_color(ctx->big_ram_lbl, lv_color_hex(PM_GREEN), 0);
        lv_obj_set_pos(ctx->big_ram_lbl, 4 * sc, 6 * sc);
        ctx->big_net_lbl = lv_label_create(b_ram);
        lv_label_set_text(ctx->big_net_lbl, "下 0 KB/s   上 0 KB/s");
        lv_obj_set_style_text_font(ctx->big_net_lbl, pm_font_body(16), 0);
        lv_obj_set_style_text_color(ctx->big_net_lbl, lv_color_hex(PM_TEXT_PRI), 0);
        lv_obj_align(ctx->big_net_lbl, LV_ALIGN_BOTTOM_LEFT, 4 * sc, -6 * sc);

        lv_obj_t *ftr = lv_label_create(ctx->root);
        lv_label_set_text(ftr, "KEY1/2 切视图  ·  KEY3 切换横屏  ·  KEY4 退出");
        lv_obj_set_style_text_font(ftr, pm_font_body(12), 0);
        lv_obj_set_style_text_color(ftr, lv_color_hex(PM_TEXT_MUTED), 0);
        lv_obj_align(ftr, LV_ALIGN_BOTTOM_MID, 0, -14 * sc);
    }

    /* Replay preserved rolling history into rebuilt chart */
    for (int i = 0; i < PM_CHART_PTS; i++) {
        lv_chart_set_next_value(ctx->chart, ctx->ser_cpu, (int32_t)ctx->hist_cpu[i]);
        lv_chart_set_next_value(ctx->chart, ctx->ser_gpu, (int32_t)ctx->hist_gpu[i]);
    }
    pm_apply_view_visibility(ctx);
}

static void pm_update_telemetry_ui(pcmon_ctx_t *ctx, const pcmon_packet_t *p, bool push_history)
{
    char buf[160], r1[32], r2[32];

    if (p->cpu_pct_x10 > ctx->cpu_peak_x10) ctx->cpu_peak_x10 = p->cpu_pct_x10;
    if (p->gpu_pct_x10 > ctx->gpu_peak_x10) ctx->gpu_peak_x10 = p->gpu_pct_x10;

    if (push_history) {
        memmove(&ctx->hist_cpu[0], &ctx->hist_cpu[1], PM_CHART_PTS - 1);
        memmove(&ctx->hist_gpu[0], &ctx->hist_gpu[1], PM_CHART_PTS - 1);
        ctx->hist_cpu[PM_CHART_PTS - 1] = (uint8_t)(p->cpu_pct_x10 / 10U);
        ctx->hist_gpu[PM_CHART_PTS - 1] = (uint8_t)(p->gpu_pct_x10 / 10U);
        lv_chart_set_next_value(ctx->chart, ctx->ser_cpu, (int32_t)(p->cpu_pct_x10 / 10U));
        lv_chart_set_next_value(ctx->chart, ctx->ser_gpu, (int32_t)(p->gpu_pct_x10 / 10U));
    }

    if (p->host_name[0]) {
        snprintf(buf, sizeof(buf), "%s · %02u:%02u:%02u",
                 p->host_name, p->hh, p->mm, p->ss);
        lv_label_set_text(ctx->hdr_host, buf);
    }

    /* CPU */
    snprintf(buf, sizeof(buf), "%u.%u%%",
             (unsigned)(p->cpu_pct_x10 / 10U), (unsigned)(p->cpu_pct_x10 % 10U));
    lv_label_set_text(ctx->cpu_val_lbl, buf);
    lv_bar_set_value(ctx->cpu_bar, (int32_t)(p->cpu_pct_x10 / 10U), LV_ANIM_OFF);

    if ((p->flags & PCMON_FLAG_CPU_TEMP) && p->cpu_temp_x10 >= 0) {
        snprintf(buf, sizeof(buf), ctx->landscape ? "%u MHz\n%d.%d °C" : "%u MHz  |  %d.%d °C",
                 (unsigned)p->cpu_freq_mhz,
                 (int)(p->cpu_temp_x10 / 10), (int)(p->cpu_temp_x10 % 10));
    } else if (p->cpu_freq_mhz > 0U) {
        snprintf(buf, sizeof(buf), ctx->landscape ? "%u MHz\n温度 --" : "%u MHz  |  温度 --",
                 (unsigned)p->cpu_freq_mhz);
    } else {
        snprintf(buf, sizeof(buf), "温度 --");
    }
    lv_label_set_text(ctx->cpu_sub_lbl, buf);

    /* GPU */
    lv_label_set_text(ctx->gpu_name_lbl, p->gpu_name[0] ? p->gpu_name : "GPU 显卡");
    snprintf(buf, sizeof(buf), "%u.%u%%",
             (unsigned)(p->gpu_pct_x10 / 10U), (unsigned)(p->gpu_pct_x10 % 10U));
    lv_label_set_text(ctx->gpu_val_lbl, buf);
    lv_bar_set_value(ctx->gpu_bar, (int32_t)(p->gpu_pct_x10 / 10U), LV_ANIM_OFF);

    char t_str[24], p_str[24], v_str[40];
    if ((p->flags & PCMON_FLAG_GPU_TEMP) && p->gpu_temp_x10 >= 0) {
        snprintf(t_str, sizeof(t_str), "%d °C", (int)(p->gpu_temp_x10 / 10));
    } else {
        snprintf(t_str, sizeof(t_str), "-- °C");
    }
    if ((p->flags & PCMON_FLAG_GPU_POWER) && p->gpu_power_x10 > 0U) {
        snprintf(p_str, sizeof(p_str), "%u W", (unsigned)(p->gpu_power_x10 / 10U));
    } else {
        snprintf(p_str, sizeof(p_str), "-- W");
    }
    if ((p->flags & PCMON_FLAG_VRAM) && p->vram_total_mb > 0U) {
        snprintf(v_str, sizeof(v_str), "显存 %lu / %lu MB",
                 (unsigned long)p->vram_used_mb, (unsigned long)p->vram_total_mb);
    } else {
        snprintf(v_str, sizeof(v_str), "显存 --");
    }
    snprintf(buf, sizeof(buf), "%s\n温度 %s  功耗 %s", v_str, t_str, p_str);
    lv_label_set_text(ctx->gpu_sub_lbl, buf);

    /* RAM */
    uint32_t ram_pct = (p->ram_total_mb > 0U)
        ? (uint32_t)(((uint64_t)p->ram_used_mb * 100ULL) / p->ram_total_mb) : 0U;
    if (ram_pct > 100U) ram_pct = 100U;
    snprintf(buf, sizeof(buf), "%lu.%lu / %lu.%lu GB (%lu%%)",
             (unsigned long)(p->ram_used_mb / 1024U),
             (unsigned long)(((p->ram_used_mb % 1024U) * 10U) / 1024U),
             (unsigned long)(p->ram_total_mb / 1024U),
             (unsigned long)(((p->ram_total_mb % 1024U) * 10U) / 1024U),
             (unsigned long)ram_pct);
    lv_label_set_text(ctx->ram_val_lbl, buf);
    lv_bar_set_value(ctx->ram_bar, (int32_t)ram_pct, LV_ANIM_OFF);

    /* Net & Disk */
    pm_fmt_rate(r1, sizeof(r1), p->net_rx_kbps);
    pm_fmt_rate(r2, sizeof(r2), p->net_tx_kbps);
    snprintf(buf, sizeof(buf), "下 %s\n上 %s", r1, r2);
    lv_label_set_text(ctx->net_val_lbl, buf);

    pm_fmt_rate(r1, sizeof(r1), p->disk_read_kbps);
    pm_fmt_rate(r2, sizeof(r2), p->disk_write_kbps);
    snprintf(buf, sizeof(buf), "R %s\nW %s", r1, r2);
    lv_label_set_text(ctx->disk_val_lbl, buf);

    snprintf(buf, sizeof(buf), "主机 %02u:%02u:%02u  |  已开机 %luh %02lum",
             p->hh, p->mm, p->ss,
             (unsigned long)(p->uptime_s / 3600U),
             (unsigned long)((p->uptime_s % 3600U) / 60U));
    lv_label_set_text(ctx->clock_lbl, buf);

    /* View 1 chart stats */
    if (ctx->landscape) {
        snprintf(buf, sizeof(buf),
                 "CPU 处理器\n当前 %u.%u%%\n峰值 %u.%u%%\n\n"
                 "GPU 显卡\n当前 %u.%u%%\n峰值 %u.%u%%",
                 (unsigned)(p->cpu_pct_x10 / 10U), (unsigned)(p->cpu_pct_x10 % 10U),
                 (unsigned)(ctx->cpu_peak_x10 / 10U), (unsigned)(ctx->cpu_peak_x10 % 10U),
                 (unsigned)(p->gpu_pct_x10 / 10U), (unsigned)(p->gpu_pct_x10 % 10U),
                 (unsigned)(ctx->gpu_peak_x10 / 10U), (unsigned)(ctx->gpu_peak_x10 % 10U));
    } else {
        snprintf(buf, sizeof(buf),
                 "CPU 当前 %u.%u%%   峰值 %u.%u%%\n"
                 "GPU 当前 %u.%u%%   峰值 %u.%u%%\n"
                 "按 KEY3 切换横屏 / 竖屏",
                 (unsigned)(p->cpu_pct_x10 / 10U), (unsigned)(p->cpu_pct_x10 % 10U),
                 (unsigned)(ctx->cpu_peak_x10 / 10U), (unsigned)(ctx->cpu_peak_x10 % 10U),
                 (unsigned)(p->gpu_pct_x10 / 10U), (unsigned)(p->gpu_pct_x10 % 10U),
                 (unsigned)(ctx->gpu_peak_x10 / 10U), (unsigned)(ctx->gpu_peak_x10 % 10U));
    }
    lv_label_set_text(ctx->chart_stat_lbl, buf);

    /* View 2 big digit */
    snprintf(buf, sizeof(buf), "%u%%", (unsigned)(p->cpu_pct_x10 / 10U));
    lv_label_set_text(ctx->big_cpu_lbl, buf);
    if ((p->flags & PCMON_FLAG_CPU_TEMP) && p->cpu_temp_x10 >= 0) {
        snprintf(buf, sizeof(buf), "%d °C", (int)(p->cpu_temp_x10 / 10));
    } else {
        snprintf(buf, sizeof(buf), "%u MHz", (unsigned)p->cpu_freq_mhz);
    }
    lv_label_set_text(ctx->big_cpu_temp, buf);

    snprintf(buf, sizeof(buf), "%u%%", (unsigned)(p->gpu_pct_x10 / 10U));
    lv_label_set_text(ctx->big_gpu_lbl, buf);
    lv_label_set_text(ctx->big_gpu_temp, t_str);

    if (ctx->landscape) {
        snprintf(buf, sizeof(buf), "RAM\n%lu%%\n%lu.%lu/%lu.%luG",
                 (unsigned long)ram_pct,
                 (unsigned long)(p->ram_used_mb / 1024U),
                 (unsigned long)(((p->ram_used_mb % 1024U) * 10U) / 1024U),
                 (unsigned long)(p->ram_total_mb / 1024U),
                 (unsigned long)(((p->ram_total_mb % 1024U) * 10U) / 1024U));
        lv_label_set_text(ctx->big_ram_lbl, buf);
        pm_fmt_rate(r1, sizeof(r1), p->net_rx_kbps);
        pm_fmt_rate(r2, sizeof(r2), p->net_tx_kbps);
        snprintf(buf, sizeof(buf), "下 %s\n上 %s", r1, r2);
        lv_label_set_text(ctx->big_net_lbl, buf);
    } else {
        snprintf(buf, sizeof(buf), "RAM %lu%%\n%lu.%lu / %lu.%lu GB",
                 (unsigned long)ram_pct,
                 (unsigned long)(p->ram_used_mb / 1024U),
                 (unsigned long)(((p->ram_used_mb % 1024U) * 10U) / 1024U),
                 (unsigned long)(p->ram_total_mb / 1024U),
                 (unsigned long)(((p->ram_total_mb % 1024U) * 10U) / 1024U));
        lv_label_set_text(ctx->big_ram_lbl, buf);
        pm_fmt_rate(r1, sizeof(r1), p->net_rx_kbps);
        pm_fmt_rate(r2, sizeof(r2), p->net_tx_kbps);
        snprintf(buf, sizeof(buf), "下 %s   上 %s", r1, r2);
        lv_label_set_text(ctx->big_net_lbl, buf);
    }
}

int app_pc_monitor_main(void)
{
    pcmon_ctx_t *ctx = (pcmon_ctx_t *)calloc(1, sizeof(*ctx));
    if (!ctx) return -1;

    ctx->landscape = true; /* Default to sleek 640x360 horizontal sensor bar; KEY3 toggles */

    usb_svc_mode_t saved_usb = USB_SVC_MODE_MTP;
    (void)usb_service_enter_temp_rndis(&saved_usb);
    net_service_set_pcmon_cb(pm_udp_cb, ctx);

    hal_input_t in;
    hal_input_init(&in);
    pm_build_ui(ctx);

    bool running = true;
    uint64_t last_status_us = 0;

    while (running && !hal_freertos_stop_requested()) {
        hal_input_event_t ev;
        while (hal_input_next_event(&in, &ev)) {
            if (!ev.pressed || ev.repeat) continue;
            if (ev.key == HAL_KEY_1) {
                ctx->view = (ctx->view + PM_VIEW_COUNT - 1) % PM_VIEW_COUNT;
                pm_apply_view_visibility(ctx);
            } else if (ev.key == HAL_KEY_2) {
                ctx->view = (ctx->view + 1) % PM_VIEW_COUNT;
                pm_apply_view_visibility(ctx);
            } else if (ev.key == HAL_KEY_3) {
                ctx->landscape = !ctx->landscape;
                pm_build_ui(ctx);
                if (ctx->connected_ui) {
                    pm_update_telemetry_ui(ctx, &ctx->latest, false);
                }
            } else if (ev.key == HAL_KEY_4) {
                running = false;
                break;
            }
        }

        uint64_t now = bsp_timer_get_us64();
        bool have_new = false;
        pcmon_packet_t snap;
        uint64_t last_rx = 0;

        taskENTER_CRITICAL();
        if (ctx->dirty) {
            snap = ctx->latest;
            ctx->dirty = false;
            have_new = true;
        }
        last_rx = ctx->last_rx_us;
        taskEXIT_CRITICAL();

        bool alive = (last_rx != 0ULL) && ((now - last_rx) < 3500000ULL);
        if (alive != ctx->connected_ui) {
            ctx->connected_ui = alive;
            lv_label_set_text(ctx->hdr_status,
                              alive ? (ctx->landscape ? "横屏 · 在线" : "竖屏 · 在线") : "等待连接");
            lv_obj_set_style_text_color(ctx->hdr_status,
                                        lv_color_hex(alive ? PM_GREEN : PM_AMBER), 0);
            pm_apply_view_visibility(ctx);
        }

        if (have_new) {
            pm_update_telemetry_ui(ctx, &snap, true);
        }

        if (!alive && (now - last_status_us) >= 500000ULL) {
            last_status_us = now;
            net_status_t ns;
            net_service_get_status(&ns);
            char nbuf[128];
            snprintf(nbuf, sizeof(nbuf), "USB 状态：%s (%s)  收包 %lu",
                     ns.link_up ? "RNDIS 已就绪" : "等待电脑枚举 RNDIS...",
                     ns.ip_str, (unsigned long)ns.rx_packets);
            lv_label_set_text(ctx->wait_net_lbl, nbuf);
        }

        lv_timer_handler();
        vTaskDelay(pdMS_TO_TICKS(16));
    }

    ui_host_set_landscape(false);
    net_service_set_pcmon_cb(NULL, NULL);
    hal_input_destroy(&in);
    usb_service_restore_temp_mode(saved_usb);
    free(ctx);
    return 0;
}
