#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "syscfg.h"

#define DISP_PANEL_WIDTH    384U
#define DISP_PANEL_HEIGHT   640U
#define DISP_SAFE_WIDTH     360U
#define DISP_SAFE_HEIGHT    640U
/* 360x640 visible window starts at x=0; columns 360..383 are right-side alignment overscan */
#define DISP_SAFE_OFFSET_X  0U

#define DISP_HWC_W          64U
#define DISP_HWC_H          64U
#define DISP_HWC_WORDS      (DISP_HWC_W * DISP_HWC_H / 32U) /* 128 words = 512 B */

typedef enum {
    DISP_FMT_C8       = 3,  /* 8bpp indexed palette (DEBE +0x1000, WORKMOD_PALETTE) */
    DISP_FMT_RGB565   = 5,
    DISP_FMT_XRGB8888 = 9,
    DISP_FMT_ARGB8888 = 10,
} disp_pixfmt_t;

typedef struct {
    bool          enabled;
    int           zpos;
    disp_pixfmt_t fmt;
    int32_t       x;
    int32_t       y;
    uint32_t      w;
    uint32_t      h;
    uint32_t      pitch_bytes;
    const void   *dma_buf;
    uint8_t       global_alpha;
    bool          use_global_alpha;
} disp_layer_snapshot_t;

int  bsp_disp_init(uint32_t board_rev, uint32_t screen_type, bool swap_br);
bool bsp_disp_probe_ssd2828(void);
void bsp_disp_set_swap_br(bool swap_br);
void bsp_disp_set_io_pol(uint32_t io_pol);
uint32_t bsp_disp_get_io_pol(void);
void bsp_disp_set_lcd_drv(uint32_t level); /* 0..3 -> Port D LCD pin drive strength */
void bsp_disp_hg4274_send_cmd(uint32_t board_rev, uint8_t cmd, const uint8_t *data, size_t len);
void bsp_disp_set_yflip(bool enable);
bool bsp_disp_get_yflip(void);
void bsp_disp_get_panel_size(uint32_t *out_w, uint32_t *out_h);
void bsp_disp_get_safe_size(uint32_t *out_w, uint32_t *out_h);
uint32_t bsp_disp_get_safe_offset_x(void);
void bsp_disp_layer_config(int layer, int zpos, disp_pixfmt_t fmt,
                           uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                           uint32_t pitch_bytes, const void *dma_buf,
                           uint8_t global_alpha, bool use_global_alpha);
void bsp_disp_layer_set_addr(int layer, const void *dma_buf);
void bsp_disp_layer_set_pos(int layer, int32_t x, int32_t y);
void bsp_disp_layer_set_alpha(int layer, uint8_t alpha);
void bsp_disp_layer_enable(int layer, bool enable);
bool bsp_disp_layer_get_snapshot(int layer, disp_layer_snapshot_t *out);
void bsp_disp_commit(void);
bool bsp_disp_wait_vsync(uint32_t timeout_ms);
uint32_t bsp_disp_get_vsync_count(void);
void bsp_disp_draw_test_pattern(uint16_t *rgb565_fb, uint32_t w, uint32_t h);

/* DEBE C8 256-color ARGB8888 palette (SUNIV_DEBE_BASE + 0x1000) */
void bsp_disp_set_palette(const uint32_t argb[256]);
void bsp_disp_get_palette(uint32_t out_argb[256]);

/* DEBE 64x64 1bpp Hardware Cursor (HWC) battery overlay (zero DRAM bandwidth) */
void bsp_hwc_battery_render_bitmap(uint32_t pat[DISP_HWC_WORDS],
                                   int percent, bool charging,
                                   bool show_percent, bool yflip);
void bsp_disp_hwc_battery_set(bool enable, int percent, bool charging,
                              bool show_percent, uint32_t argb_color);
void bsp_disp_hwc_battery_get(bool *enabled, int *percent, bool *charging,
                              bool *show_percent, uint32_t *argb_color);

/* DEBE Visual Panic Screen (0033-sun4i-panic-screen, zero heap, raw MMIO) */
void bsp_disp_panic_screen(const char *title, const char *detail);
void bsp_disp_panic_preview(uint32_t duration_ms);

/* Pure ST12 right-black-bar detector & aspect-cover crop calculator (host-testable) */
uint32_t bsp_disp_detect_st12_right_bar(const uint8_t *y_plane,
                                        uint32_t src_w, uint32_t src_h,
                                        uint32_t tiled_stride);
void bsp_disp_calc_cover_crop(uint32_t src_w, uint32_t src_h,
                              uint32_t dst_w, uint32_t dst_h,
                              uint32_t *out_cx, uint32_t *out_cy,
                              uint32_t *out_cw, uint32_t *out_ch);

/* Display Engine Front-End (DEFE) video scanout -> DEBE Layer 0 (zpos 0) */
int  bsp_disp_video_set_fb(uint32_t src_w, uint32_t src_h,
                           uint32_t dst_x, uint32_t dst_y,
                           uint32_t dst_w, uint32_t dst_h,
                           uint32_t tiled_stride,
                           const void *y_dma, const void *uv_dma);
int  bsp_disp_video_set_fb_crop(uint32_t buf_w, uint32_t buf_h,
                                uint32_t crop_x, uint32_t crop_y,
                                uint32_t crop_w, uint32_t crop_h,
                                uint32_t dst_x, uint32_t dst_y,
                                uint32_t dst_w, uint32_t dst_h,
                                uint32_t tiled_stride,
                                const void *y_dma, const void *uv_dma);
void bsp_disp_video_enable(bool enable);
void bsp_disp_video_release_scratch(void);
bool bsp_disp_video_get_state(uint32_t *src_w, uint32_t *src_h,
                              uint32_t *dst_x, uint32_t *dst_y,
                              uint32_t *dst_w, uint32_t *dst_h,
                              uint32_t *tiled_stride,
                              const void **y_dma, const void **uv_dma);
void bsp_disp_fill_tiled_nv12_black(void *buf, uint32_t tiled_stride,
                                    uint32_t uv_offset, uint32_t total_bytes);

/* Allwinner F1C100s/F1C200s DEBE silicon quirk (drm_app_neo Issue #22):
 * DEBE replicates the last pixel (x = w - 1) of the final visible line across
 * the entire line. Pin both (w-1, 0) (inverted BOE) and (w-1, h-1) (upright
 * panels) to opaque black 0xFF000000U on 32-bit ARGB8888 layers so white/light
 * corner pixels never stretch into a 1px full-width white line. */
static inline void bsp_disp_pin_debe_lastline_argb32(uint32_t *fb, uint32_t w, uint32_t h)
{
    if (!fb || w == 0U || h == 0U) {
        return;
    }
    uint32_t *top_corner = &fb[(size_t)(w - 1U)];
    uint32_t *bot_corner = &fb[(size_t)(h - 1U) * (size_t)w + (size_t)(w - 1U)];
    *top_corner = 0xFF000000U;
    *bot_corner = 0xFF000000U;
#if defined(__arm__) && !defined(EPASS_HOST_TEST)
    uintptr_t a0 = (uintptr_t)top_corner & ~(uintptr_t)31U;
    uintptr_t a1 = (uintptr_t)bot_corner & ~(uintptr_t)31U;
    uint32_t zero = 0U;
    __asm__ volatile(
        "mcr p15, 0, %0, c7, c10, 1\n\t"
        "mcr p15, 0, %1, c7, c10, 1\n\t"
        "mcr p15, 0, %2, c7, c10, 4\n\t"
        :
        : "r"(a0), "r"(a1), "r"(zero)
        : "memory");
#endif
}

/* B0.1 SSD2828 diagnostic readback (non-destructive; assumes PA2 already high) */
uint16_t bsp_disp_ssd2828_read_reg(uint8_t reg);
