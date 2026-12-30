#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SCREENSHOT_W 360U
#define SCREENSHOT_H 640U
#define SCREENSHOT_BMP_HEADER_SIZE 54U
#define SCREENSHOT_BMP_TOTAL_SIZE  (SCREENSHOT_BMP_HEADER_SIZE + SCREENSHOT_W * SCREENSHOT_H * 3U)

typedef struct {
    bool           has_video;
    uint32_t       vid_src_w, vid_src_h;
    uint32_t       vid_dst_x, vid_dst_y, vid_dst_w, vid_dst_h;
    uint32_t       vid_stride;
    const uint8_t *vid_y;
    const uint8_t *vid_uv;

    bool           has_overlay;
    bool           ov_is_argb8888;
    int32_t        ov_x, ov_y;
    uint32_t       ov_w, ov_h, ov_pitch;
    uint8_t        ov_alpha;
    const uint16_t *ov_rgb565;
    const uint8_t  *ov_argb;

    bool           has_ui;
    bool           ui_is_argb8888;
    int32_t        ui_x, ui_y;
    uint32_t       ui_w, ui_h, ui_pitch;
    uint8_t        ui_alpha;
    const uint16_t *ui_rgb565;
    const uint8_t  *ui_argb;

    bool           has_hwc;
    int32_t        hwc_x, hwc_y;
    uint32_t       hwc_argb;
    uint32_t       hwc_pat[128];
} screenshot_scene_t;

/* Pure / host-testable BMP header, aspect-fit scaler & single-row full-layer compositors */
void screenshot_build_bmp_header(uint8_t hdr[54], uint32_t w, uint32_t h);
void screenshot_composite_row_bgr(const screenshot_scene_t *sc, uint32_t y,
                                  uint8_t *out_bgr, uint32_t w);
void screenshot_calc_scaled_dims(uint32_t src_w, uint32_t src_h,
                                 uint32_t max_w, uint32_t max_h,
                                 uint32_t *out_w, uint32_t *out_h);
void screenshot_composite_row_rgb565_scaled(const screenshot_scene_t *sc,
                                            uint32_t src_w, uint32_t src_h,
                                            uint32_t dst_y, uint32_t dst_w, uint32_t dst_h,
                                            uint8_t *out_rgb565_le);

#ifndef EPASS_HOST_TEST
typedef int (*screenshot_write_fn_t)(const uint8_t *data, size_t len, void *ctx);

/* Capture live DEBE Layer 0 + Layer 1 + Layer 2 + HWC into a 24-bit BMP stream */
int screenshot_capture_stream(screenshot_write_fn_t write_cb, void *ctx);

/* Pure in-RAM downsampled DEBE composite frame -> RGB565 LE (zero FatFs / zero Flash writes) */
int screenshot_capture_rgb565_scaled(uint8_t *out_buf, size_t out_cap,
                                     uint32_t max_w, uint32_t max_h,
                                     uint32_t *out_w, uint32_t *out_h);

/* Capture live DEBE composite screenshot to a FatFs/VFS path (e.g. "1:/screenshot.bmp") */
int screenshot_save_bmp(const char *path);
#endif
