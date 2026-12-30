#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "render/fbdraw.h"
#include "ui_metrics.h"
#include "utils/log.h"
#include "utils/stb_image.h"
#include "utils/cacheassets.h"
#include <lvgl/lvgl.h>
#include "lvgl/src/misc/lv_text_private.h"

/* --------------------------------------------------------------------------
 * Minimal host stubs for fbdraw.c (test font with asymmetric glyphs 'A' & 'Z')
 *
 * Glyph 'A' (6x8, T-shaped):
 *   row 0 (字头): all 6 columns inked (col 0..5)
 *   row 1..7:     only center stem col 3 inked
 *
 * Glyph 'Z' (6x8, L-shaped):
 *   row 0..6:     only left stem col 0 inked
 *   row 7 (字底): all 6 columns inked (col 0..5)
 * -------------------------------------------------------------------------- */

void log_log(int level, const char *file, int line, const char *fmt, ...)
{
    (void)level;
    (void)file;
    (void)line;
    (void)fmt;
}

unsigned char *stbi_load(char const *filename, int *x, int *y, int *comp, int req_comp)
{
    (void)filename;
    (void)x;
    (void)y;
    (void)comp;
    (void)req_comp;
    return NULL;
}

void stbi_image_free(void *retval_from_stbi_load)
{
    free(retval_from_stbi_load);
}

void cacheassets_get_asset_from_global(cacheasset_asset_id_t asset_id, int *w, int *h, uint8_t **pixdata)
{
    (void)asset_id;
    if (w) *w = 0;
    if (h) *h = 0;
    if (pixdata) *pixdata = NULL;
}

static uint32_t stub_utf8_next(const char *txt, uint32_t *i)
{
    uint32_t pos = i ? *i : 0u;
    uint8_t c = (uint8_t)txt[pos];
    if (c == 0) return 0u;
    if (i) *i = pos + 1u;
    return (uint32_t)c;
}

uint32_t (*const lv_text_encoded_next)(const char *, uint32_t *) = stub_utf8_next;

lv_draw_buf_handlers_t *lv_draw_buf_get_font_handlers(void)
{
    return NULL;
}

lv_draw_buf_t *lv_draw_buf_create_ex(const lv_draw_buf_handlers_t *handlers, uint32_t w, uint32_t h,
                                     lv_color_format_t cf, uint32_t stride)
{
    (void)handlers;
    uint32_t eff_stride = (stride == LV_STRIDE_AUTO || stride < w) ? w : stride;
    lv_draw_buf_t *buf = (lv_draw_buf_t *)calloc(1, sizeof(lv_draw_buf_t));
    if (!buf) return NULL;
    buf->data = (uint8_t *)calloc((size_t)eff_stride * (size_t)h, 1);
    if (!buf->data) {
        free(buf);
        return NULL;
    }
    buf->unaligned_data = buf->data;
    buf->data_size = eff_stride * h;
    buf->header.w = w;
    buf->header.h = h;
    buf->header.stride = eff_stride;
    buf->header.cf = cf;
    return buf;
}

void lv_draw_buf_destroy(lv_draw_buf_t *draw_buf)
{
    if (!draw_buf) return;
    free(draw_buf->unaligned_data);
    free(draw_buf);
}

bool lv_font_get_glyph_dsc(const lv_font_t *font_p, lv_font_glyph_dsc_t *dsc_out,
                           uint32_t letter, uint32_t letter_next)
{
    if (!font_p || !font_p->get_glyph_dsc) return false;
    memset(dsc_out, 0, sizeof(*dsc_out));
    dsc_out->resolved_font = font_p;
    return font_p->get_glyph_dsc(font_p, dsc_out, letter, letter_next);
}

int32_t lv_font_get_line_height(const lv_font_t *font_p)
{
    return font_p ? font_p->line_height : 0;
}

uint16_t lv_font_get_glyph_width(const lv_font_t *font, uint32_t letter, uint32_t letter_next)
{
    lv_font_glyph_dsc_t g;
    if (!lv_font_get_glyph_dsc(font, &g, letter, letter_next)) return 0;
    return g.adv_w;
}

const void *lv_font_get_glyph_bitmap(lv_font_glyph_dsc_t *g_dsc, lv_draw_buf_t *draw_buf)
{
    if (!g_dsc || !g_dsc->resolved_font || !g_dsc->resolved_font->get_glyph_bitmap) return NULL;
    return g_dsc->resolved_font->get_glyph_bitmap(g_dsc, draw_buf);
}

void lv_font_glyph_release_draw_data(lv_font_glyph_dsc_t *g_dsc)
{
    (void)g_dsc;
}

/* Custom asymmetric 6x8 bitmap font */
static bool test_font_get_glyph_dsc(const lv_font_t *font, lv_font_glyph_dsc_t *dsc,
                                    uint32_t letter, uint32_t letter_next)
{
    (void)font;
    (void)letter_next;
    if (letter != 'A' && letter != 'Z') return false;
    dsc->adv_w = 8;
    dsc->box_w = 6;
    dsc->box_h = 8;
    dsc->ofs_x = 0;
    dsc->ofs_y = 0;
    dsc->gid.index = letter;
    dsc->format = LV_FONT_GLYPH_FORMAT_A8;
    return true;
}

static const void *test_font_get_glyph_bitmap(lv_font_glyph_dsc_t *g_dsc, lv_draw_buf_t *draw_buf)
{
    uint32_t letter = g_dsc->gid.index;
    uint32_t stride = draw_buf->header.stride;
    memset(draw_buf->data, 0, draw_buf->data_size);

    if (letter == 'A') {
        /* T-shaped: top bar at row 0 (字头), vertical stem at col 3 */
        for (int col = 0; col < 6; col++) {
            draw_buf->data[0 * stride + col] = 0xFF;
        }
        for (int row = 0; row < 8; row++) {
            draw_buf->data[row * stride + 3] = 0xFF;
        }
    } else if (letter == 'Z') {
        /* L-shaped: vertical stem at col 0, bottom bar at row 7 (字底) */
        for (int row = 0; row < 8; row++) {
            draw_buf->data[row * stride + 0] = 0xFF;
        }
        for (int col = 0; col < 6; col++) {
            draw_buf->data[7 * stride + col] = 0xFF;
        }
    }
    return draw_buf;
}

static const lv_font_t s_test_font = {
    .get_glyph_dsc = test_font_get_glyph_dsc,
    .get_glyph_bitmap = test_font_get_glyph_bitmap,
    .line_height = 8,
    .base_line = 0,
};

static uint32_t px_at(const fbdraw_fb_t *fb, int x, int y)
{
    return fb->vaddr[(size_t)y * (size_t)fb->width + (size_t)x];
}

static void test_barcode_text_cw90_and_bottom_aligned(void)
{
    const int W = 80;
    const int H = 160;
    const uint32_t SENTINEL = 0xFF112233u;

    uint32_t *mem = (uint32_t *)malloc((size_t)W * (size_t)H * sizeof(uint32_t));
    assert(mem != NULL);
    for (int i = 0; i < W * H; i++) mem[i] = SENTINEL;

    fbdraw_fb_t fb = { .vaddr = mem, .width = W, .height = H, .fmt = FBDRAW_FMT_ARGB8888 };
    fbdraw_rect_t rect = { .x = 10, .y = 20, .w = 40, .h = 120 };

    fbdraw_barcode_rot90(&fb, &rect, "AZ", &s_test_font);

    const int font_h = 8;
    const int gap = S(3);
    const int bold_dx = S(1);
    const int barcode_h = rect.w - font_h - gap; /* 29 */
    const int text_x0 = rect.x + barcode_h + gap; /* 42 */
    /* "AZ": 'A' at [0..5] (+faux bold -> [0..6]), adv 8, 'Z' at [8..13] (+faux bold -> [8..14]) -> used_w = 15 */
    const int used_w = 14 + bold_dx;
    const int text_y0 = rect.y + (rect.h - used_w); /* 20 + 105 = 125 */

    /* 1. Outer sentinel pixels untouched */
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            bool inside = (x >= rect.x && x < rect.x + rect.w && y >= rect.y && y < rect.y + rect.h);
            if (!inside) {
                assert(px_at(&fb, x, y) == SENTINEL);
            }
        }
    }

    /* 2. Barcode exists in left zone [rect.x .. rect.x + barcode_h) and bottom-aligned */
    int barcode_black_count = 0;
    int barcode_max_y = -1;
    for (int y = rect.y; y < rect.y + rect.h; y++) {
        for (int x = rect.x; x < rect.x + barcode_h; x++) {
            uint32_t p = px_at(&fb, x, y);
            assert(p == 0xFFFFFFFFu || p == 0xFF000000u);
            if (p == 0xFF000000u) {
                barcode_black_count++;
                if (y > barcode_max_y) barcode_max_y = y;
            }
        }
    }
    assert(barcode_black_count > 0);
    /* Code128 bars start near bottom of rect (within quiet-zone tolerance) */
    assert(barcode_max_y >= rect.y + rect.h - 24);

    /* 3. Gap column [rect.x + barcode_h .. text_x0) is solid white */
    for (int y = rect.y; y < rect.y + rect.h; y++) {
        for (int x = rect.x + barcode_h; x < text_x0; x++) {
            assert(px_at(&fb, x, y) == 0xFFFFFFFFu);
        }
    }

    /* 4. Bottom alignment: above text_y0 in text zone is pure white */
    for (int y = rect.y; y < text_y0; y++) {
        for (int x = text_x0; x < rect.x + rect.w; x++) {
            assert(px_at(&fb, x, y) == 0xFFFFFFFFu);
        }
    }

    /* 5. +90° CW reading order (top->bottom: 'A' then 'Z'), faux bold (+S(1)), & orientation (head right, base left):
     *    - 'A' (T-shaped + faux bold) occupies y in [text_y0 .. text_y0 + 6]:
     *      head (local_y = 0) at x = text_x0 + 7 (rightmost, near rainbow bar): all 7 rows black!
     *      base (local_y = 7) at x = text_x0 + 0 (leftmost, near barcode): y = text_y0 + 3 and + 4 black (2px faux-bold stem)!
     */
    for (int dy = 0; dy < 6 + bold_dx; dy++) {
        assert(px_at(&fb, text_x0 + 7, text_y0 + dy) == 0xFF000000u);
        uint32_t expected_left = (dy == 3 || dy == 3 + bold_dx) ? 0xFF000000u : 0xFFFFFFFFu;
        assert(px_at(&fb, text_x0 + 0, text_y0 + dy) == expected_left);
    }

    /*    - 'Z' (L-shaped + faux bold) occupies y in [text_y0 + 8 .. text_y0 + 14], ending flush at rect.y + rect.h - 1:
     *      base (local_y = 7) at x = text_x0 + 0 (leftmost, near barcode): all 7 rows black!
     *      head (local_y = 0) at x = text_x0 + 7 (rightmost, near rainbow bar): y = text_y0 + 8 and + 9 black!
     */
    assert(text_y0 + 13 + bold_dx == rect.y + rect.h - 1);
    for (int dy = 0; dy < 6 + bold_dx; dy++) {
        assert(px_at(&fb, text_x0 + 0, text_y0 + 8 + dy) == 0xFF000000u);
        uint32_t expected_right = (dy == 0 || dy == bold_dx) ? 0xFF000000u : 0xFFFFFFFFu;
        assert(px_at(&fb, text_x0 + 7, text_y0 + 8 + dy) == expected_right);
    }

    /* 6. Pixel-exact parity with faux-bold fbdraw_text_rot90() on the same text bounding box */
    uint32_t *ref_mem = (uint32_t *)malloc((size_t)W * (size_t)H * sizeof(uint32_t));
    assert(ref_mem != NULL);
    for (int i = 0; i < W * H; i++) ref_mem[i] = 0xFFFFFFFFu;
    fbdraw_fb_t ref_fb = { .vaddr = ref_mem, .width = W, .height = H, .fmt = FBDRAW_FMT_ARGB8888 };
    fbdraw_rect_t ref_rect = { .x = text_x0, .y = text_y0, .w = font_h, .h = used_w };
    fbdraw_text_rot90(&ref_fb, &ref_rect, "AZ", &s_test_font, 0xFF000000u, 0);
    fbdraw_rect_t ref_rect_bold = { .x = text_x0, .y = text_y0 + bold_dx, .w = font_h, .h = used_w - bold_dx };
    fbdraw_text_rot90(&ref_fb, &ref_rect_bold, "AZ", &s_test_font, 0xFF000000u, 0);

    for (int y = text_y0; y < text_y0 + used_w; y++) {
        for (int x = text_x0; x < text_x0 + font_h; x++) {
            assert(px_at(&fb, x, y) == px_at(&ref_fb, x, y));
        }
    }

    free(ref_mem);
    free(mem);
    printf("  [PASS] fbdraw_barcode_rot90 +90deg CW faux-bold orientation, bottom alignment & parity\n");
}

static void test_barcode_early_return_when_too_narrow(void)
{
    uint32_t mem[32 * 32];
    for (int i = 0; i < 32 * 32; i++) mem[i] = 0xFFAABBCCu;

    fbdraw_fb_t fb = { .vaddr = mem, .width = 32, .height = 32, .fmt = FBDRAW_FMT_ARGB8888 };
    /* rect.w = 6 < font_height(8) + S(3) -> barcode_height < 0, must free buf and leave fb untouched */
    fbdraw_rect_t narrow = { .x = 2, .y = 2, .w = 6, .h = 20 };
    fbdraw_barcode_rot90(&fb, &narrow, "AZ", &s_test_font);

    for (int i = 0; i < 32 * 32; i++) {
        assert(mem[i] == 0xFFAABBCCu);
    }
    printf("  [PASS] fbdraw_barcode_rot90 narrow rect early return safety\n");
}

int main(void)
{
    printf("Running test_fbdraw_barcode...\n");
    test_barcode_text_cw90_and_bottom_aligned();
    test_barcode_early_return_when_too_narrow();
    printf("All test_fbdraw_barcode tests passed!\n");
    return 0;
}
