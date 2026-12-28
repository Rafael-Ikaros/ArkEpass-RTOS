#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "boot_splash.h"

static void put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static void test_parse_espl_and_static(void)
{
    uint8_t buf[12 + 4 * 4 * 2 * 3];
    memset(buf, 0, sizeof(buf));
    memcpy(buf, "ESPL", 4);
    put_le16(buf + 4, 4);
    put_le16(buf + 6, 4);
    put_le16(buf + 8, 3);
    put_le16(buf + 10, 40);

    boot_splash_header_t hdr;
    assert(boot_splash_parse_header(buf, sizeof(buf), &hdr));
    assert(hdr.is_animated);
    assert(hdr.width == 4 && hdr.height == 4);
    assert(hdr.frame_count == 3 && hdr.delay_ms == 40);
    assert(hdr.data_offset == 12 && hdr.frame_bytes == 32);

    /* Truncated ESPL must fail */
    assert(!boot_splash_parse_header(buf, sizeof(buf) - 1, &hdr));

    /* Static splash */
    uint8_t sbuf[4 + 8 * 6 * 2];
    memset(sbuf, 0, sizeof(sbuf));
    put_le16(sbuf + 0, 8);
    put_le16(sbuf + 2, 6);
    assert(boot_splash_parse_header(sbuf, sizeof(sbuf), &hdr));
    assert(!hdr.is_animated);
    assert(hdr.width == 8 && hdr.height == 6 && hdr.frame_count == 1);
    assert(hdr.data_offset == 4 && hdr.frame_bytes == 96);
    assert(!boot_splash_parse_header(sbuf, sizeof(sbuf) - 2, &hdr));
}

static void test_blit_and_text_render(void)
{
    uint16_t fb[360 * 640];
    uint16_t img[10 * 10];
    memset(fb, 0, sizeof(fb));
    for (int i = 0; i < 100; i++) {
        img[i] = 0xF800U;
    }
    boot_splash_blit_rgb565_centered(fb, 360, 640, img, 10, 10);
    /* Centered at x=(360-10)/2=175, y=(640-10)/2=315 */
    assert(fb[315 * 360 + 175] == 0xF800U);
    assert(fb[324 * 360 + 184] == 0xF800U);
    assert(fb[314 * 360 + 175] == 0x0000U);

    /* Centered text at y=560 */
    boot_splash_draw_text_centered(fb, 360, 640, 560, "Power By Ikaros Momo", 0xB596U);
    int lit = 0;
    int min_x = 360, max_x = -1;
    for (int y = 560; y < 576; y++) {
        for (int x = 0; x < 360; x++) {
            if (fb[y * 360 + x] == 0xB596U) {
                lit++;
                if (x < min_x) min_x = x;
                if (x > max_x) max_x = x;
            }
        }
    }
    assert(lit > 100);
    /* Visual centering check: left margin and right margin within 2 px */
    int left_margin = min_x;
    int right_margin = 359 - max_x;
    assert(abs(left_margin - right_margin) <= 2);
}

static void test_logo_text_y_and_bios_non_overlap(void)
{
    /* 360x640 (scale=1): Clean at y=560, BIOS above band_top=548 at y=520 */
    int clean_y = boot_splash_logo_text_y(360, 640, 0);
    int bios_y = boot_splash_logo_text_y(360, 640, 1);
    assert(clean_y == 560);
    assert(bios_y == 520);
    assert(bios_y + 16 < 640 - 92); /* strictly above BIOS bottom band_top */

    /* 800x1280 (scale=2): Clean at y=1120, BIOS above band_top=1096 at y=1040 */
    assert(boot_splash_logo_text_y(800, 1280, 0) == 1120);
    assert(boot_splash_logo_text_y(800, 1280, 1) == 1040);

    /* Render splash.txt + BIOS chrome on 360x640, then simulate progress update;
     * verify splash.txt pixels survive untouched above the progress bar band. */
    static uint16_t fb[360 * 640];
    memset(fb, 0, sizeof(fb));
    const uint16_t txt_col = 0xB596U;
    boot_splash_draw_text_centered(fb, 360, 640, bios_y, "Power By Ikaros Momo", txt_col);

    int lit_before = 0;
    for (int y = bios_y; y < bios_y + 16; y++) {
        for (int x = 0; x < 360; x++) {
            if (fb[y * 360 + x] == txt_col) lit_before++;
        }
    }
    assert(lit_before > 100);

    boot_splash_draw_bios_chrome(fb, 360, 640, 1, 4, "F1C200s 600MHz", "Display & DEBE Ready");
    boot_splash_draw_bios_chrome(fb, 360, 640, 4, 4, "F1C200s 600MHz", "Video Ready");

    int lit_after = 0;
    for (int y = bios_y; y < bios_y + 16; y++) {
        for (int x = 0; x < 360; x++) {
            if (fb[y * 360 + x] == txt_col) lit_after++;
        }
    }
    assert(lit_after == lit_before);
}

static void test_rgba_alpha_blend_light_bg(void)
{
    /* Warm ivory light background (#F3EDE2 -> RGB565 0xF77C) */
    const uint16_t light_bg = (uint16_t)(((0xF3U >> 3) << 11) | ((0xEDU >> 2) << 5) | (0xE2U >> 3));
    uint16_t fb[16 * 16];
    for (int i = 0; i < 16 * 16; i++) {
        fb[i] = light_bg;
    }
    /* 4x1 RGBA strip: alpha=0 (transparent), alpha=255 (pure red), alpha=128 (mid blend), alpha=255 (Rhine orange) */
    const uint8_t rgba[4 * 4] = {
        0x00, 0x00, 0x00, 0x00, /* transparent -> must keep light_bg without black box */
        0xFF, 0x00, 0x00, 0xFF, /* opaque red -> 0xF800 */
        0x00, 0x00, 0x00, 0x80, /* 50% black over light_bg -> medium grey, strictly darker than light_bg and brighter than black */
        0xE8, 0x72, 0x2A, 0xFF, /* opaque Rhine orange */
    };
    blit_rgba_alpha_blend_centered(fb, 16, 16, rgba, 4, 1, light_bg);
    /* Centered at x=(16-4)/2=6, y=(16-1)/2=7 */
    assert(fb[7 * 16 + 6] == light_bg);
    assert(fb[7 * 16 + 7] == 0xF800U);
    assert(fb[7 * 16 + 8] != 0x0000U && fb[7 * 16 + 8] != light_bg);
    const uint16_t orange565 = (uint16_t)(((0xE8U >> 3) << 11) | ((0x72U >> 2) << 5) | (0x2AU >> 3));
    assert(fb[7 * 16 + 9] == orange565);
}

int main(void)
{
    test_parse_espl_and_static();
    test_blit_and_text_render();
    test_logo_text_y_and_bios_non_overlap();
    test_rgba_alpha_blend_light_bg();
    printf("test_boot_splash: ALL PASSED\n");
    return 0;
}
