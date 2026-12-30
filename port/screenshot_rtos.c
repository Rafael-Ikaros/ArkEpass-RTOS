#include "screenshot_rtos.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static inline uint8_t clamp_u8(int v)
{
    if (v < 0) return 0U;
    if (v > 255) return 255U;
    return (uint8_t)v;
}

/* Sample a single pixel from Allwinner 32x32 MB32_NV12 tiled Y & UV planes */
static void sample_mb32_nv12(const uint8_t *y_plane, const uint8_t *uv_plane,
                             uint32_t stride, uint32_t sx, uint32_t sy,
                             uint8_t *r_out, uint8_t *g_out, uint8_t *b_out)
{
    uint32_t tx = sx >> 5;
    uint32_t ty = sy >> 5;
    uint32_t tiles_per_row = stride >> 5;
    uint32_t y_off = (ty * tiles_per_row + tx) * 1024U + (sy & 31U) * 32U + (sx & 31U);
    int Y = (int)y_plane[y_off] - 16;

    uint32_t cx = sx & ~1U;
    uint32_t cy = sy >> 1;
    uint32_t c_tx = cx >> 5;
    uint32_t c_ty = cy >> 5;
    uint32_t uv_off = (c_ty * tiles_per_row + c_tx) * 1024U + (cy & 31U) * 32U + (cx & 31U);
    int U = (int)uv_plane[uv_off] - 128;
    int V = (int)uv_plane[uv_off + 1U] - 128;

    /* BT.601 studio-swing YUV -> RGB */
    int c = 298 * Y + 128;
    *r_out = clamp_u8((c + 409 * V) >> 8);
    *g_out = clamp_u8((c - 100 * U - 208 * V) >> 8);
    *b_out = clamp_u8((c + 516 * U) >> 8);
}

void screenshot_build_bmp_header(uint8_t hdr[54], uint32_t w, uint32_t h)
{
    uint32_t row_bytes = (w * 3U + 3U) & ~3U;
    uint32_t img_bytes = row_bytes * h;
    uint32_t file_bytes = 54U + img_bytes;

    memset(hdr, 0, 54U);
    hdr[0] = 'B'; hdr[1] = 'M';
    hdr[2] = (uint8_t)(file_bytes & 0xFFU);
    hdr[3] = (uint8_t)((file_bytes >> 8) & 0xFFU);
    hdr[4] = (uint8_t)((file_bytes >> 16) & 0xFFU);
    hdr[5] = (uint8_t)((file_bytes >> 24) & 0xFFU);
    hdr[10] = 54U; /* pixel offset */
    hdr[14] = 40U; /* BITMAPINFOHEADER */
    hdr[18] = (uint8_t)(w & 0xFFU);
    hdr[19] = (uint8_t)((w >> 8) & 0xFFU);
    hdr[22] = (uint8_t)(h & 0xFFU);
    hdr[23] = (uint8_t)((h >> 8) & 0xFFU);
    hdr[26] = 1U;  /* planes */
    hdr[28] = 24U; /* 24-bit BGR */
    hdr[34] = (uint8_t)(img_bytes & 0xFFU);
    hdr[35] = (uint8_t)((img_bytes >> 8) & 0xFFU);
    hdr[36] = (uint8_t)((img_bytes >> 16) & 0xFFU);
    hdr[37] = (uint8_t)((img_bytes >> 24) & 0xFFU);
}

static inline void composite_pixel(const screenshot_scene_t *sc, uint32_t x, uint32_t y,
                                   uint8_t *r_out, uint8_t *g_out, uint8_t *b_out)
{
    uint8_t r = 0, g = 0, b = 0;

    /* Layer 0: DEFE tiled NV12 video */
    if (sc->has_video && sc->vid_y && sc->vid_uv &&
        x >= sc->vid_dst_x && x < sc->vid_dst_x + sc->vid_dst_w &&
        y >= sc->vid_dst_y && y < sc->vid_dst_y + sc->vid_dst_h) {
        uint32_t sx = ((x - sc->vid_dst_x) * sc->vid_src_w) / sc->vid_dst_w;
        uint32_t sy = ((y - sc->vid_dst_y) * sc->vid_src_h) / sc->vid_dst_h;
        if (sx >= sc->vid_src_w) sx = sc->vid_src_w - 1U;
        if (sy >= sc->vid_src_h) sy = sc->vid_src_h - 1U;
        sample_mb32_nv12(sc->vid_y, sc->vid_uv, sc->vid_stride, sx, sy, &r, &g, &b);
    }

    /* Layer 1: Overlay (ARGB8888/XRGB8888 or RGB565 portrait split UI) */
    if (sc->has_overlay &&
        (int32_t)x >= sc->ov_x && (int32_t)x < sc->ov_x + (int32_t)sc->ov_w &&
        (int32_t)y >= sc->ov_y && (int32_t)y < sc->ov_y + (int32_t)sc->ov_h) {
        uint32_t lx = (uint32_t)((int32_t)x - sc->ov_x);
        uint32_t ly = (uint32_t)((int32_t)y - sc->ov_y);
        if ((sc->ov_is_argb8888 || !sc->ov_rgb565) && sc->ov_argb) {
            const uint8_t *px = sc->ov_argb + ly * sc->ov_pitch + lx * 4U;
            uint32_t a = ((uint32_t)px[3] * (uint32_t)sc->ov_alpha) / 255U;
            if (a == 255U) {
                b = px[0]; g = px[1]; r = px[2];
            } else if (a > 0U) {
                uint32_t inv = 255U - a;
                b = (uint8_t)((px[0] * a + b * inv) / 255U);
                g = (uint8_t)((px[1] * a + g * inv) / 255U);
                r = (uint8_t)((px[2] * a + r * inv) / 255U);
            }
        } else if (sc->ov_rgb565) {
            const uint16_t *row = (const uint16_t *)((const uint8_t *)sc->ov_rgb565 + ly * sc->ov_pitch);
            uint16_t c565 = row[lx];
            uint8_t or_ = (uint8_t)(((c565 >> 11) & 0x1FU) << 3);
            uint8_t og_ = (uint8_t)(((c565 >> 5) & 0x3FU) << 2);
            uint8_t ob_ = (uint8_t)((c565 & 0x1FU) << 3);
            or_ |= or_ >> 5; og_ |= og_ >> 6; ob_ |= ob_ >> 5;
            if (sc->ov_alpha == 255U) {
                r = or_; g = og_; b = ob_;
            } else if (sc->ov_alpha > 0U) {
                uint32_t a = sc->ov_alpha, inv = 255U - a;
                r = (uint8_t)((or_ * a + r * inv) / 255U);
                g = (uint8_t)((og_ * a + g * inv) / 255U);
                b = (uint8_t)((ob_ * a + b * inv) / 255U);
            }
        }
    }

    /* Layer 2: LVGL UI (ARGB8888 transparent Next UI or RGB565 boot splash) */
    if (sc->has_ui &&
        (int32_t)x >= sc->ui_x && (int32_t)x < sc->ui_x + (int32_t)sc->ui_w &&
        (int32_t)y >= sc->ui_y && (int32_t)y < sc->ui_y + (int32_t)sc->ui_h) {
        uint32_t lx = (uint32_t)((int32_t)x - sc->ui_x);
        uint32_t ly = (uint32_t)((int32_t)y - sc->ui_y);
        if (sc->ui_is_argb8888 && sc->ui_argb) {
            const uint8_t *px = sc->ui_argb + ly * sc->ui_pitch + lx * 4U;
            uint32_t a = ((uint32_t)px[3] * (uint32_t)sc->ui_alpha) / 255U;
            if (a == 255U) {
                b = px[0]; g = px[1]; r = px[2];
            } else if (a > 0U) {
                uint32_t inv = 255U - a;
                b = (uint8_t)((px[0] * a + b * inv) / 255U);
                g = (uint8_t)((px[1] * a + g * inv) / 255U);
                r = (uint8_t)((px[2] * a + r * inv) / 255U);
            }
        } else if (sc->ui_rgb565) {
            const uint16_t *row = (const uint16_t *)((const uint8_t *)sc->ui_rgb565 + ly * sc->ui_pitch);
            uint16_t c565 = row[lx];
            uint8_t ur = (uint8_t)(((c565 >> 11) & 0x1FU) << 3);
            uint8_t ug = (uint8_t)(((c565 >> 5) & 0x3FU) << 2);
            uint8_t ub = (uint8_t)((c565 & 0x1FU) << 3);
            ur |= ur >> 5; ug |= ug >> 6; ub |= ub >> 5;
            if (sc->ui_alpha == 255U) {
                r = ur; g = ug; b = ub;
            } else if (sc->ui_alpha > 0U) {
                uint32_t a = sc->ui_alpha, inv = 255U - a;
                r = (uint8_t)((ur * a + r * inv) / 255U);
                g = (uint8_t)((ug * a + g * inv) / 255U);
                b = (uint8_t)((ub * a + b * inv) / 255U);
            }
        }
    }

    /* HWC 64x64 1bpp battery overlay (highest priority) */
    if (sc->has_hwc &&
        (int32_t)x >= sc->hwc_x && (int32_t)x < sc->hwc_x + 64 &&
        (int32_t)y >= sc->hwc_y && (int32_t)y < sc->hwc_y + 64) {
        uint32_t hx = (uint32_t)((int32_t)x - sc->hwc_x);
        uint32_t hy = (uint32_t)((int32_t)y - sc->hwc_y);
        if ((sc->hwc_pat[hy * 2U + (hx >> 5)] & (1U << (hx & 31U))) != 0U) {
            uint32_t a = (sc->hwc_argb >> 24) & 0xFFU;
            uint8_t hr = (uint8_t)((sc->hwc_argb >> 16) & 0xFFU);
            uint8_t hg = (uint8_t)((sc->hwc_argb >> 8) & 0xFFU);
            uint8_t hb = (uint8_t)(sc->hwc_argb & 0xFFU);
            if (a == 255U) {
                r = hr; g = hg; b = hb;
            } else if (a > 0U) {
                uint32_t inv = 255U - a;
                r = (uint8_t)((hr * a + r * inv) / 255U);
                g = (uint8_t)((hg * a + g * inv) / 255U);
                b = (uint8_t)((hb * a + b * inv) / 255U);
            }
        }
    }

    *r_out = r;
    *g_out = g;
    *b_out = b;
}

void screenshot_composite_row_bgr(const screenshot_scene_t *sc, uint32_t y,
                                  uint8_t *out_bgr, uint32_t w)
{
    if (!sc || !out_bgr) return;

    for (uint32_t x = 0; x < w; x++) {
        uint8_t r = 0, g = 0, b = 0;
        composite_pixel(sc, x, y, &r, &g, &b);
        out_bgr[x * 3U + 0U] = b;
        out_bgr[x * 3U + 1U] = g;
        out_bgr[x * 3U + 2U] = r;
    }
}

void screenshot_calc_scaled_dims(uint32_t src_w, uint32_t src_h,
                                 uint32_t max_w, uint32_t max_h,
                                 uint32_t *out_w, uint32_t *out_h)
{
    uint32_t dw = src_w ? src_w : SCREENSHOT_W;
    uint32_t dh = src_h ? src_h : SCREENSHOT_H;
    if (max_w == 0U) max_w = dw;
    if (max_h == 0U) max_h = dh;

    if (dw > max_w || dh > max_h) {
        if ((uint64_t)dw * (uint64_t)max_h >= (uint64_t)dh * (uint64_t)max_w) {
            dh = (uint32_t)(((uint64_t)dh * (uint64_t)max_w) / (uint64_t)dw);
            dw = max_w;
        } else {
            dw = (uint32_t)(((uint64_t)dw * (uint64_t)max_h) / (uint64_t)dh);
            dh = max_h;
        }
    }
    if (dw == 0U) dw = 1U;
    if (dh == 0U) dh = 1U;
    if (out_w) *out_w = dw;
    if (out_h) *out_h = dh;
}

void screenshot_composite_row_rgb565_scaled(const screenshot_scene_t *sc,
                                            uint32_t src_w, uint32_t src_h,
                                            uint32_t dst_y, uint32_t dst_w, uint32_t dst_h,
                                            uint8_t *out_rgb565_le)
{
    if (!sc || !out_rgb565_le || src_w == 0U || src_h == 0U ||
        dst_w == 0U || dst_h == 0U || dst_y >= dst_h) {
        return;
    }
    uint32_t sy = (uint32_t)(((uint64_t)dst_y * (uint64_t)src_h) / (uint64_t)dst_h);
    if (sy >= src_h) sy = src_h - 1U;

    for (uint32_t dx = 0; dx < dst_w; dx++) {
        uint32_t sx = (uint32_t)(((uint64_t)dx * (uint64_t)src_w) / (uint64_t)dst_w);
        if (sx >= src_w) sx = src_w - 1U;
        uint8_t r = 0, g = 0, b = 0;
        composite_pixel(sc, sx, sy, &r, &g, &b);
        uint16_t px565 = (uint16_t)((((uint16_t)r & 0xF8U) << 8) |
                                    (((uint16_t)g & 0xFCU) << 3) |
                                    ((uint16_t)b >> 3));
        out_rgb565_le[dx * 2U + 0U] = (uint8_t)(px565 & 0xFFU);
        out_rgb565_le[dx * 2U + 1U] = (uint8_t)((px565 >> 8) & 0xFFU);
    }
}

#ifndef EPASS_HOST_TEST

#include "bsp_disp.h"
#include "ff.h"
#include "vfs_storage.h"

static void snapshot_live_scene(screenshot_scene_t *sc)
{
    memset(sc, 0, sizeof(*sc));

    const void *vy = NULL, *vuv = NULL;
    if (bsp_disp_video_get_state(&sc->vid_src_w, &sc->vid_src_h,
                                 &sc->vid_dst_x, &sc->vid_dst_y,
                                 &sc->vid_dst_w, &sc->vid_dst_h,
                                 &sc->vid_stride, &vy, &vuv)) {
        sc->has_video = (vy && vuv && sc->vid_dst_w > 0U && sc->vid_dst_h > 0U);
        sc->vid_y = (const uint8_t *)vy;
        sc->vid_uv = (const uint8_t *)vuv;
    }

    disp_layer_snapshot_t l1;
    if (bsp_disp_layer_get_snapshot(1, &l1) && l1.enabled && l1.dma_buf) {
        if (l1.fmt == DISP_FMT_ARGB8888 || l1.fmt == DISP_FMT_XRGB8888) {
            sc->has_overlay = true;
            sc->ov_is_argb8888 = true;
            sc->ov_x = l1.x; sc->ov_y = l1.y;
            sc->ov_w = l1.w; sc->ov_h = l1.h;
            sc->ov_pitch = l1.pitch_bytes;
            sc->ov_alpha = l1.use_global_alpha ? l1.global_alpha : 255U;
            sc->ov_argb = (const uint8_t *)l1.dma_buf;
        } else if (l1.fmt == DISP_FMT_RGB565) {
            sc->has_overlay = true;
            sc->ov_is_argb8888 = false;
            sc->ov_x = l1.x; sc->ov_y = l1.y;
            sc->ov_w = l1.w; sc->ov_h = l1.h;
            sc->ov_pitch = l1.pitch_bytes;
            sc->ov_alpha = l1.use_global_alpha ? l1.global_alpha : 255U;
            sc->ov_rgb565 = (const uint16_t *)l1.dma_buf;
        }
    }

    disp_layer_snapshot_t l2;
    if (bsp_disp_layer_get_snapshot(2, &l2) && l2.enabled && l2.dma_buf) {
        if (l2.fmt == DISP_FMT_ARGB8888 || l2.fmt == DISP_FMT_XRGB8888) {
            sc->has_ui = true;
            sc->ui_is_argb8888 = true;
            sc->ui_x = l2.x; sc->ui_y = l2.y;
            sc->ui_w = l2.w; sc->ui_h = l2.h;
            sc->ui_pitch = l2.pitch_bytes;
            sc->ui_alpha = l2.use_global_alpha ? l2.global_alpha : 255U;
            sc->ui_argb = (const uint8_t *)l2.dma_buf;
        } else if (l2.fmt == DISP_FMT_RGB565) {
            sc->has_ui = true;
            sc->ui_is_argb8888 = false;
            sc->ui_x = l2.x; sc->ui_y = l2.y;
            sc->ui_w = l2.w; sc->ui_h = l2.h;
            sc->ui_pitch = l2.pitch_bytes;
            sc->ui_alpha = l2.use_global_alpha ? l2.global_alpha : 255U;
            sc->ui_rgb565 = (const uint16_t *)l2.dma_buf;
        }
    }

    bool hwc_en = false, hwc_chrg = false, hwc_sp = false;
    int hwc_pct = 0;
    uint32_t hwc_col = 0xFFFFFFFFUL;
    uint32_t sw = SCREENSHOT_W, sh = SCREENSHOT_H;
    bsp_disp_get_safe_size(&sw, &sh);
    bsp_disp_hwc_battery_get(&hwc_en, &hwc_pct, &hwc_chrg, &hwc_sp, &hwc_col);
    if (hwc_en) {
        sc->has_hwc = true;
        sc->hwc_x = (int32_t)sw - 64 - 8;
        sc->hwc_y = 8;
        sc->hwc_argb = hwc_col;
        bsp_hwc_battery_render_bitmap(sc->hwc_pat, hwc_pct, hwc_chrg, hwc_sp, false);
    }
}

void screenshot_snapshot_live_scene_public(screenshot_scene_t *sc)
{
    snapshot_live_scene(sc);
}

int screenshot_capture_stream(screenshot_write_fn_t write_cb, void *ctx)
{
    if (!write_cb) return -1;
    screenshot_scene_t sc;
    snapshot_live_scene(&sc);

    uint32_t sw = SCREENSHOT_W, sh = SCREENSHOT_H;
    bsp_disp_get_safe_size(&sw, &sh);
    uint32_t row_bytes = (sw * 3U + 3U) & ~3U;

    uint8_t hdr[54];
    screenshot_build_bmp_header(hdr, sw, sh);
    if (write_cb(hdr, sizeof(hdr), ctx) != 0) {
        return -1;
    }

    uint8_t *row_bgr = (uint8_t *)calloc(1, row_bytes);
    if (!row_bgr) return -1;

    /* Standard bottom-up BMP scan order */
    int rc = 0;
    for (int32_t y = (int32_t)sh - 1; y >= 0; y--) {
        screenshot_composite_row_bgr(&sc, (uint32_t)y, row_bgr, sw);
        if (write_cb(row_bgr, row_bytes, ctx) != 0) {
            rc = -1;
            break;
        }
    }
    free(row_bgr);
    return rc;
}

int screenshot_capture_rgb565_scaled(uint8_t *out_buf, size_t out_cap,
                                     uint32_t max_w, uint32_t max_h,
                                     uint32_t *out_w, uint32_t *out_h)
{
    if (!out_buf || !out_w || !out_h || max_w == 0U || max_h == 0U) {
        return -1;
    }
    screenshot_scene_t sc;
    snapshot_live_scene(&sc);

    uint32_t sw = SCREENSHOT_W, sh = SCREENSHOT_H;
    bsp_disp_get_safe_size(&sw, &sh);

    uint32_t dw = 0, dh = 0;
    screenshot_calc_scaled_dims(sw, sh, max_w, max_h, &dw, &dh);

    size_t row_bytes = (size_t)dw * 2U;
    size_t need = row_bytes * (size_t)dh;
    if (need == 0U || need > out_cap) {
        return -1;
    }

    for (uint32_t y = 0; y < dh; y++) {
        screenshot_composite_row_rgb565_scaled(&sc, sw, sh, y, dw, dh,
                                               out_buf + (size_t)y * row_bytes);
    }

    *out_w = dw;
    *out_h = dh;
    return 0;
}

static int file_write_cb(const uint8_t *data, size_t len, void *ctx)
{
    FIL *fil = (FIL *)ctx;
    UINT bw = 0;
    return (f_write(fil, data, (UINT)len, &bw) == FR_OK && bw == (UINT)len) ? 0 : -1;
}

int screenshot_save_bmp(const char *path)
{
    const char *target = (path && path[0]) ? path : "1:/screenshot.bmp";
    char fpath[256];
    if (target[0] == '0' || target[0] == '1') {
        snprintf(fpath, sizeof(fpath), "%s", target);
    } else if (!vfs_resolve_path(target, fpath, sizeof(fpath))) {
        return -1;
    }

    FIL fil;
    if (f_open(&fil, fpath, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK) {
        return -1;
    }
    int rc = screenshot_capture_stream(file_write_cb, &fil);
    f_close(&fil);
    return rc;
}

#endif /* !EPASS_HOST_TEST */
