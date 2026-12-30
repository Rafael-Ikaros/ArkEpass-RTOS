#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "boot_splash.h"
#include "operator_catalog.h"
#include "screenshot_rtos.h"
#include "soft_clock.h"

static void test_soft_clock(void)
{
    char buf[48];
    soft_clock_init(8);
    assert(!soft_clock_is_set());
    soft_clock_format_hm_at(0ULL, buf, sizeof(buf));
    assert(strcmp(buf, "--:--") == 0);

    /* 2026-12-19 12:00:00 UTC = 1797681600 -> UTC+8 = 20:00:00 */
    soft_clock_set_epoch(1797681600ULL, 8, 1000000ULL);
    assert(soft_clock_is_set());
    /* +90 seconds later -> 20:01:30 */
    soft_clock_format_hm_at(91000000ULL, buf, sizeof(buf));
    assert(strcmp(buf, "20:01") == 0);

    soft_clock_format_iso_at(91000000ULL, buf, sizeof(buf));
    assert(strcmp(buf, "2026-12-19 20:01:30 UTC+8") == 0);
    printf("[PASS] test_soft_clock\n");
}

static void test_sha256_and_json_escape(void)
{
    char hex[65];
    /* NIST FIPS 180-4 empty string */
    epass_sha256_hex((const uint8_t *)"", 0, hex);
    assert(strcmp(hex, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") == 0);

    /* NIST FIPS 180-4 "abc" */
    epass_sha256_hex((const uint8_t *)"abc", 3, hex);
    assert(strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);

    char esc[64];
    operator_catalog_escape_json("Amiya \"Leader\"\nLine2\\", esc, sizeof(esc));
    assert(strcmp(esc, "Amiya \\\"Leader\\\"\\nLine2\\\\") == 0);
    printf("[PASS] test_sha256_and_json_escape\n");
}

static void test_bios_chrome(void)
{
    static uint16_t fb[360 * 640];
    memset(fb, 0, sizeof(fb));
    boot_splash_draw_bios_chrome(fb, 360, 640, 2, 4, "F1C200s 408MHz", "Storage OK");

    uint32_t top_nonzero = 0, bot_nonzero = 0;
    for (uint32_t y = 0; y < 96; y++) {
        for (uint32_t x = 0; x < 360; x++) {
            if (fb[y * 360 + x] != 0) top_nonzero++;
        }
    }
    for (uint32_t y = 550; y < 640; y++) {
        for (uint32_t x = 0; x < 360; x++) {
            if (fb[y * 360 + x] != 0) bot_nonzero++;
        }
    }
    assert(top_nonzero > 500U);
    assert(bot_nonzero > 1000U);
    printf("[PASS] test_bios_chrome (top=%u bot=%u)\n", top_nonzero, bot_nonzero);
}

static void test_screenshot_compositor(void)
{
    uint8_t hdr[54];
    screenshot_build_bmp_header(hdr, 360, 640);
    assert(hdr[0] == 'B' && hdr[1] == 'M');
    uint32_t fsz = (uint32_t)hdr[2] | ((uint32_t)hdr[3] << 8) |
                   ((uint32_t)hdr[4] << 16) | ((uint32_t)hdr[5] << 24);
    assert(fsz == SCREENSHOT_BMP_TOTAL_SIZE);

    /* Composite: Layer 0 green-ish NV12 + Layer 1 50% red ARGB + Layer 2 blue RGB565 + HWC white pixel */
    static uint8_t y_plane[32 * 32];
    static uint8_t uv_plane[32 * 32];
    memset(y_plane, 16, sizeof(y_plane));   /* black luma */
    memset(uv_plane, 128, sizeof(uv_plane));

    uint8_t ov_px[4 * 4];
    for (int i = 0; i < 4; i++) {
        /* BGRA: pure red at 50% alpha (128) */
        ov_px[i * 4 + 0] = 0;
        ov_px[i * 4 + 1] = 0;
        ov_px[i * 4 + 2] = 255;
        ov_px[i * 4 + 3] = 128;
    }

    uint16_t ui_px[4] = { 0x001FU, 0x001FU, 0x001FU, 0x001FU }; /* Pure blue RGB565 */

    screenshot_scene_t sc;
    memset(&sc, 0, sizeof(sc));
    sc.has_video = true;
    sc.vid_src_w = 32; sc.vid_src_h = 32;
    sc.vid_dst_x = 0; sc.vid_dst_y = 0; sc.vid_dst_w = 16; sc.vid_dst_h = 16;
    sc.vid_stride = 32; sc.vid_y = y_plane; sc.vid_uv = uv_plane;

    sc.has_overlay = true;
    sc.ov_x = 0; sc.ov_y = 0; sc.ov_w = 4; sc.ov_h = 1; sc.ov_pitch = 16;
    sc.ov_alpha = 255; sc.ov_argb = ov_px;

    sc.has_ui = true;
    sc.ui_x = 2; sc.ui_y = 0; sc.ui_w = 2; sc.ui_h = 1; sc.ui_pitch = 4;
    sc.ui_alpha = 255; sc.ui_rgb565 = ui_px;

    sc.has_hwc = true;
    sc.hwc_x = 0; sc.hwc_y = 0; sc.hwc_argb = 0xFF00FF00U; /* opaque green */
    sc.hwc_pat[0] = (1U << 3); /* pixel x=3, y=0 ON */

    uint8_t row[16 * 3];
    screenshot_composite_row_bgr(&sc, 0, row, 16);

    /* x=0: black video + 50% red overlay -> R~128, G=0, B=0 */
    assert(row[0 * 3 + 2] >= 120 && row[0 * 3 + 2] <= 135);
    assert(row[0 * 3 + 1] == 0 && row[0 * 3 + 0] == 0);
    /* x=2: opaque blue RGB565 UI overwrites overlay -> B=255, G=0, R=0 */
    assert(row[2 * 3 + 0] == 255 && row[2 * 3 + 1] == 0 && row[2 * 3 + 2] == 0);
    /* x=3: HWC opaque green pixel sits above UI -> G=255, R=0, B=0 */
    assert(row[3 * 3 + 1] == 255 && row[3 * 3 + 2] == 0 && row[3 * 3 + 0] == 0);

    /* Layer 1 RGB565 (portrait split UI bottom pane): pure green 0x07E0 */
    uint16_t ov565[4] = { 0x07E0U, 0x07E0U, 0x07E0U, 0x07E0U };
    screenshot_scene_t sc2;
    memset(&sc2, 0, sizeof(sc2));
    sc2.has_overlay = true;
    sc2.ov_is_argb8888 = false;
    sc2.ov_x = 1; sc2.ov_y = 0; sc2.ov_w = 4; sc2.ov_h = 1; sc2.ov_pitch = 8;
    sc2.ov_alpha = 255; sc2.ov_rgb565 = ov565;
    memset(row, 0, sizeof(row));
    screenshot_composite_row_bgr(&sc2, 0, row, 16);
    assert(row[0 * 3 + 0] == 0 && row[0 * 3 + 1] == 0 && row[0 * 3 + 2] == 0);
    assert(row[1 * 3 + 0] == 0 && row[1 * 3 + 1] == 255 && row[1 * 3 + 2] == 0);
    assert(row[4 * 3 + 0] == 0 && row[4 * 3 + 1] == 255 && row[4 * 3 + 2] == 0);
    assert(row[5 * 3 + 0] == 0 && row[5 * 3 + 1] == 0 && row[5 * 3 + 2] == 0);

    /* Scaled aspect-fit dimensions: 360x640 -> 180x320, 800x1280 -> 200x320 */
    uint32_t dw = 0, dh = 0;
    screenshot_calc_scaled_dims(360U, 640U, 180U, 320U, &dw, &dh);
    assert(dw == 180U && dh == 320U);
    screenshot_calc_scaled_dims(800U, 1280U, 200U, 320U, &dw, &dh);
    assert(dw == 200U && dh == 320U);
    screenshot_calc_scaled_dims(160U, 200U, 240U, 360U, &dw, &dh);
    assert(dw == 160U && dh == 200U);

    /* Pure in-RAM downsampled RGB565 LE compositor (16x16 -> 8x8, step=2) */
    uint8_t row565[8 * 2];
    memset(row565, 0, sizeof(row565));
    screenshot_composite_row_rgb565_scaled(&sc, 16U, 16U, 0U, 8U, 8U, row565);
    /* dx=0 -> sx=0 (50% red: R~128, G=0, B=0 -> RGB565 R5=16 -> 0x8000) */
    uint16_t p0 = (uint16_t)(row565[0] | ((uint16_t)row565[1] << 8));
    assert((p0 >> 11) >= 15U && (p0 >> 11) <= 17U);
    assert(((p0 >> 5) & 0x3FU) == 0U && (p0 & 0x1FU) == 0U);
    /* dx=1 -> sx=2 (opaque blue UI: R=0, G=0, B=255 -> 0x001F LE) */
    uint16_t p1 = (uint16_t)(row565[2] | ((uint16_t)row565[3] << 8));
    assert(p1 == 0x001FU);

    /* Verify RGB565 LE byte order for pure green (0x07E0 -> lo=0xE0, hi=0x07) */
    memset(row565, 0, sizeof(row565));
    screenshot_composite_row_rgb565_scaled(&sc2, 16U, 16U, 0U, 8U, 8U, row565);
    /* dx=1 -> sx=2 (inside sc2 overlay x=1..4 -> pure green 0x07E0) */
    assert(row565[2] == 0xE0U && row565[3] == 0x07U);

    printf("[PASS] test_screenshot_compositor\n");
}

int main(void)
{
    test_soft_clock();
    test_sha256_and_json_escape();
    test_bios_chrome();
    test_screenshot_compositor();
    printf("ALL PHASE C HOST TESTS PASSED\n");
    return 0;
}
