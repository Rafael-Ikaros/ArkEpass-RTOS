#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bsp_lradc.h"
#include "bsp_disp.h"
#include "bsp_cedrus.h"

static void test_battery_ocv_and_charging(void)
{
    bsp_battery_info_t bi;

    /* Invalid / negative raw */
    bsp_battery_calc_from_raw(-1, &bi);
    assert(!bi.present && !bi.charging && bi.percent == 0);

    /* Unconnected / 0 mV */
    bsp_battery_calc_from_raw(0, &bi);
    assert(!bi.present && !bi.charging && bi.percent == 0);

    /* Empty 3600 mV -> raw ~= 3600 * 4095000 / 6882000 = 2142 */
    bsp_battery_calc_from_raw(2142, &bi);
    assert(bi.present && !bi.charging && bi.capacity_reliable);
    assert(bi.voltage_mv >= 3598U && bi.voltage_mv <= 3602U);
    assert(bi.percent == 0);

    /* Midpoint 3900 mV -> raw ~= 2321 -> 50% */
    bsp_battery_calc_from_raw(2321, &bi);
    assert(bi.present && !bi.charging && bi.capacity_reliable);
    assert(bi.voltage_mv >= 3898U && bi.voltage_mv <= 3902U);
    assert(bi.percent == 50);

    /* Full 4200 mV -> raw ~= 2499 -> 100% */
    bsp_battery_calc_from_raw(2499, &bi);
    assert(bi.present && !bi.charging && bi.capacity_reliable);
    assert(bi.voltage_mv >= 4198U && bi.voltage_mv <= 4202U);
    assert(bi.percent == 100);

    /* Charging threshold raw = 2600 -> 4370 mV -> charging=true, capacity_reliable=false */
    bsp_battery_calc_from_raw(2600, &bi);
    assert(bi.present && bi.charging && !bi.capacity_reliable);
    assert(bi.voltage_mv == 4370U);

    /* Saturated / floating high ADC (e.g. battery-less B0.1 PA1 raw=4095 -> 6882 mV) must NOT report present */
    bsp_battery_calc_from_raw(4095, &bi);
    assert(!bi.present && !bi.charging && !bi.capacity_reliable && bi.percent == 0);
    assert(bi.voltage_mv == 6882U);

    bsp_battery_calc_from_raw(4090, &bi);
    assert(!bi.present && !bi.charging && !bi.capacity_reliable && bi.percent == 0);

    /* Out-of-range over-voltage (> 4600 mV) also filtered out */
    bsp_battery_calc_from_raw(2800, &bi);
    assert(bi.voltage_mv > BSP_BAT_PRESENT_MAX_MV);
    assert(!bi.present && !bi.charging && !bi.capacity_reliable && bi.percent == 0);

    /* Monotonic sweep across OCV curve */
    int prev_pct = -1;
    for (int raw = 2100; raw <= 2550; raw += 10) {
        bsp_battery_calc_from_raw(raw, &bi);
        assert(bi.percent >= prev_pct);
        prev_pct = bi.percent;
    }
    printf("[PASS] test_battery_ocv_and_charging\n");
}

static uint32_t count_bits(const uint32_t pat[DISP_HWC_WORDS])
{
    uint32_t total = 0;
    for (uint32_t i = 0; i < DISP_HWC_WORDS; i++) {
        uint32_t v = pat[i];
        while (v) {
            total += v & 1U;
            v >>= 1;
        }
    }
    return total;
}

static void test_hwc_battery_bitmap(void)
{
    uint32_t pat0[DISP_HWC_WORDS], pat50[DISP_HWC_WORDS], pat100[DISP_HWC_WORDS];
    uint32_t pat_chrg[DISP_HWC_WORDS], pat_flip[DISP_HWC_WORDS];

    bsp_hwc_battery_render_bitmap(pat0, 0, false, true, false);
    bsp_hwc_battery_render_bitmap(pat50, 50, false, true, false);
    bsp_hwc_battery_render_bitmap(pat100, 100, false, true, false);
    bsp_hwc_battery_render_bitmap(pat_chrg, 50, true, false, false);
    bsp_hwc_battery_render_bitmap(pat_flip, 50, false, true, true);

    uint32_t b0 = count_bits(pat0);
    uint32_t b50 = count_bits(pat50);
    uint32_t b100 = count_bits(pat100);
    uint32_t bchrg = count_bits(pat_chrg);

    /* Outline + digits must be non-empty, and higher charge fills more pixels */
    assert(b0 > 100U);
    assert(b50 > b0);
    assert(b100 > b50);
    assert(bchrg > 100U);
    assert(memcmp(pat_chrg, pat50, sizeof(pat50)) != 0);

    /* Y-flip must mirror row r with row 63-r exactly */
    for (uint32_t r = 0; r < DISP_HWC_H; r++) {
        uint32_t m = DISP_HWC_H - 1U - r;
        assert(pat_flip[r * 2U] == pat50[m * 2U]);
        assert(pat_flip[r * 2U + 1U] == pat50[m * 2U + 1U]);
    }
    printf("[PASS] test_hwc_battery_bitmap (b0=%u b50=%u b100=%u bchrg=%u)\n",
           b0, b50, b100, bchrg);
}

static void test_cedrus_sdrot_logic(void)
{
    uint32_t op = 99U;

    /* Pure angles */
    assert(bsp_cedrus_sdrot_normalize_op(0, false, false, &op) == 0 && op == BSP_CEDRUS_SDROT_OP_0);
    assert(bsp_cedrus_sdrot_normalize_op(90, false, false, &op) == 0 && op == BSP_CEDRUS_SDROT_OP_90);
    assert(bsp_cedrus_sdrot_normalize_op(180, false, false, &op) == 0 && op == BSP_CEDRUS_SDROT_OP_180);
    assert(bsp_cedrus_sdrot_normalize_op(270, false, false, &op) == 0 && op == BSP_CEDRUS_SDROT_OP_270);

    /* Mirrors and compositions */
    assert(bsp_cedrus_sdrot_normalize_op(0, true, false, &op) == 0 && op == BSP_CEDRUS_SDROT_OP_HMIRROR);
    assert(bsp_cedrus_sdrot_normalize_op(0, false, true, &op) == 0 && op == BSP_CEDRUS_SDROT_OP_VMIRROR);
    assert(bsp_cedrus_sdrot_normalize_op(0, true, true, &op) == 0 && op == BSP_CEDRUS_SDROT_OP_180);
    assert(bsp_cedrus_sdrot_normalize_op(180, true, true, &op) == 0 && op == BSP_CEDRUS_SDROT_OP_0);
    assert(bsp_cedrus_sdrot_normalize_op(180, true, false, &op) == 0 && op == BSP_CEDRUS_SDROT_OP_VMIRROR);
    assert(bsp_cedrus_sdrot_normalize_op(180, false, true, &op) == 0 && op == BSP_CEDRUS_SDROT_OP_HMIRROR);
    assert(bsp_cedrus_sdrot_normalize_op(90, true, true, &op) == 0 && op == BSP_CEDRUS_SDROT_OP_270);

    /* Forbidden unverified combinations (op 6/7) and bad angles */
    assert(bsp_cedrus_sdrot_normalize_op(90, true, false, &op) != 0);
    assert(bsp_cedrus_sdrot_normalize_op(270, false, true, &op) != 0);
    assert(bsp_cedrus_sdrot_normalize_op(45, false, false, &op) != 0);

    /* Never sets bit 4 (bus-hang guard) */
    for (uint32_t a = 0; a < 360; a += 90) {
        for (int hf = 0; hf <= 1; hf++) {
            for (int vf = 0; vf <= 1; vf++) {
                if (bsp_cedrus_sdrot_normalize_op(a, hf != 0, vf != 0, &op) == 0) {
                    assert(op <= 5U);
                }
            }
        }
    }

    /* ST12 buffer geometry for 360x640 and 640x360 */
    uint32_t stride = 0, uv = 0, sz = 0;
    bsp_cedrus_st12_layout(360, 640, &stride, &uv, &sz);
    assert(stride == 384U);
    assert(uv == 384U * 640U);
    assert(sz == 384U * 640U + (384U * 640U) / 2U);

    bsp_cedrus_st12_layout(640, 360, &stride, &uv, &sz);
    assert(stride == 640U);
    assert(uv == 640U * 384U);
    assert(sz == 640U * 384U + (640U * 384U) / 2U);

    printf("[PASS] test_cedrus_sdrot_logic\n");
}

static void st12_set_px(uint8_t *y_plane, uint32_t tiled_stride, uint32_t x, uint32_t y, uint8_t v)
{
    uint32_t tiles_x = tiled_stride >> 5;
    uint32_t tile_idx = (y >> 5) * tiles_x + (x >> 5);
    y_plane[(tile_idx << 10) + ((y & 31U) << 5) + (x & 31U)] = v;
}

static void st12_fill_rect(uint8_t *y_plane, uint32_t tiled_stride,
                           uint32_t x0, uint32_t y0, uint32_t w, uint32_t h, uint8_t v)
{
    for (uint32_t y = y0; y < y0 + h; y++) {
        for (uint32_t x = x0; x < x0 + w; x++) {
            st12_set_px(y_plane, tiled_stride, x, y, v);
        }
    }
}

static void test_st12_right_bar_and_cover_crop(void)
{
    /* 1. 384x640 buffer (stride=384, 20 tile rows = 245760 bytes) */
    uint32_t stride384 = 384U;
    size_t sz384 = (size_t)stride384 * 640U;
    uint8_t *y384 = (uint8_t *)malloc(sz384);
    assert(y384 != NULL);

    /* Dark fade-in frame (all Y=16) -> must return 0 (undecided) */
    memset(y384, 0x10, sz384);
    assert(bsp_disp_detect_st12_right_bar(y384, 384U, 640U, stride384) == 0U);

    /* Legacy 384x640 with 24px right black bar [360..383] -> detect 360 */
    st12_fill_rect(y384, stride384, 0U, 0U, 360U, 640U, 140U);
    assert(bsp_disp_detect_st12_right_bar(y384, 384U, 640U, stride384) == 360U);

    /* Legacy 384x640 with 2px H.264 ringing at x=360..361 -> still snaps to 360 */
    st12_fill_rect(y384, stride384, 360U, 0U, 2U, 640U, 32U);
    assert(bsp_disp_detect_st12_right_bar(y384, 384U, 640U, stride384) == 360U);

    /* Full-frame 384x640 (content all the way to x=383) -> must NOT crop */
    st12_fill_rect(y384, stride384, 360U, 0U, 24U, 640U, 128U);
    assert(bsp_disp_detect_st12_right_bar(y384, 384U, 640U, stride384) == 384U);
    free(y384);

    /* 2. 768x1280 buffer with 48px right black bar [720..767] -> detect 720 */
    uint32_t stride768 = 768U;
    size_t sz768 = (size_t)stride768 * 1280U;
    uint8_t *y768 = (uint8_t *)malloc(sz768);
    assert(y768 != NULL);
    memset(y768, 0x10, sz768);
    st12_fill_rect(y768, stride768, 0U, 0U, 720U, 1280U, 150U);
    assert(bsp_disp_detect_st12_right_bar(y768, 768U, 1280U, stride768) == 720U);
    st12_fill_rect(y768, stride768, 720U, 0U, 48U, 1280U, 150U);
    assert(bsp_disp_detect_st12_right_bar(y768, 768U, 1280U, stride768) == 768U);
    free(y768);

    /* 3. Generic 400x640 with 24px right black bar (stride=416) -> detect 376 */
    uint32_t stride416 = 416U;
    size_t sz416 = (size_t)stride416 * 640U;
    uint8_t *y416 = (uint8_t *)malloc(sz416);
    assert(y416 != NULL);
    memset(y416, 0x10, sz416);
    st12_fill_rect(y416, stride416, 0U, 0U, 376U, 640U, 130U);
    assert(bsp_disp_detect_st12_right_bar(y416, 400U, 640U, stride416) == 376U);
    free(y416);

    /* 3b. Regression: native 9:16 360x640 (stride=384) dark intro with centered bright emblem
     * must NEVER be cropped to 300px */
    uint32_t stride360 = 384U;
    size_t sz360 = (size_t)stride360 * 640U;
    uint8_t *y360 = (uint8_t *)malloc(sz360);
    assert(y360 != NULL);
    memset(y360, 0x10, sz360);
    st12_fill_rect(y360, stride360, 120U, 200U, 120U, 240U, 220U);
    assert(bsp_disp_detect_st12_right_bar(y360, 360U, 640U, stride360) == 360U);
    free(y360);

    /* 4. Cover crop aspect calculations */
    uint32_t cx = 99U, cy = 99U, cw = 0U, ch = 0U;
    bsp_disp_calc_cover_crop(360U, 640U, 360U, 640U, &cx, &cy, &cw, &ch);
    assert(cx == 0U && cy == 0U && cw == 360U && ch == 640U);

    bsp_disp_calc_cover_crop(720U, 1280U, 360U, 640U, &cx, &cy, &cw, &ch);
    assert(cx == 0U && cy == 0U && cw == 720U && ch == 1280U);

    bsp_disp_calc_cover_crop(384U, 640U, 360U, 640U, &cx, &cy, &cw, &ch);
    assert(cx == 12U && cy == 0U && cw == 360U && ch == 640U);

    bsp_disp_calc_cover_crop(768U, 1280U, 720U, 1280U, &cx, &cy, &cw, &ch);
    assert(cx == 24U && cy == 0U && cw == 720U && ch == 1280U);

    bsp_disp_calc_cover_crop(360U, 640U, 800U, 1280U, &cx, &cy, &cw, &ch);
    assert(cx == 0U && cy == 32U && cw == 360U && ch == 576U);

    printf("[PASS] test_st12_right_bar_and_cover_crop\n");
}

static void test_debe_pin_lastline_argb32(void)
{
    const uint32_t w = 16U;
    const uint32_t h = 8U;
    uint32_t fb[16U * 8U];

    /* Null / zero-dimension safety */
    bsp_disp_pin_debe_lastline_argb32(NULL, w, h);
    bsp_disp_pin_debe_lastline_argb32(fb, 0U, h);
    bsp_disp_pin_debe_lastline_argb32(fb, w, 0U);

    /* Fill every pixel with bright white opaque 0xFFFFFFFFU */
    for (uint32_t i = 0; i < w * h; i++) {
        fb[i] = 0xFFFFFFFFU;
    }

    bsp_disp_pin_debe_lastline_argb32(fb, w, h);

    /* Exactly (w-1, 0) and (w-1, h-1) pinned to opaque black 0xFF000000U */
    const uint32_t top_idx = w - 1U;
    const uint32_t bot_idx = (h - 1U) * w + (w - 1U);
    assert(fb[top_idx] == 0xFF000000U);
    assert(fb[bot_idx] == 0xFF000000U);

    /* All neighboring and remaining pixels untouched */
    for (uint32_t i = 0; i < w * h; i++) {
        if (i == top_idx || i == bot_idx) continue;
        assert(fb[i] == 0xFFFFFFFFU);
    }

    printf("[PASS] test_debe_pin_lastline_argb32\n");
}

int main(void)
{
    test_battery_ocv_and_charging();
    test_hwc_battery_bitmap();
    test_cedrus_sdrot_logic();
    test_st12_right_bar_and_cover_crop();
    test_debe_pin_lastline_argb32();
    printf("ALL PHASE A HOST TESTS PASSED\n");
    return 0;
}
