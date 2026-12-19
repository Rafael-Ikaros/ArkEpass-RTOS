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

int main(void)
{
    test_parse_espl_and_static();
    test_blit_and_text_render();
    printf("test_boot_splash: ALL PASSED\n");
    return 0;
}
