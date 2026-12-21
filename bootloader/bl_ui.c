#include "bl_ui.h"
#include "bl_font.h"
#include "bsp_disp.h"
#include "bsp_pwm.h"
#include "bsp_dma_pool.h"
#include <stdio.h>
#include <string.h>

static uint16_t *s_fb = NULL;
static int       s_fb_scale = 1;               /* 2 on >=640px high-DPI panels (B0.1 800x1280 / 720p) */
static int       s_fb_w = (int)DISP_SAFE_WIDTH;
static int       s_fb_h = (int)DISP_SAFE_HEIGHT;

static void bind_layer(void)
{
    uint32_t sw = DISP_SAFE_WIDTH, sh = DISP_SAFE_HEIGHT;
    bsp_disp_get_safe_size(&sw, &sh);
    int want_scale = (sw >= 640U && sh >= 1000U) ? 2 : 1;
    uint32_t want_w = (want_scale == 2) ? sw : DISP_SAFE_WIDTH;
    uint32_t want_h = (want_scale == 2) ? sh : DISP_SAFE_HEIGHT;
    if (!s_fb) {
        /* Allocate up to 800x1280x2 (2.0 MiB, fits in 3 MiB BL DMA pool) once so runtime
         * panel switching between 360x640 and 800x1280 fills the entire panel edge-to-edge. */
        s_fb = (uint16_t *)bsp_dma_pool_alloc(800U * 1280U * 2U, 4096U);
        if (!s_fb) {
            want_scale = 1;
            want_w = DISP_SAFE_WIDTH;
            want_h = DISP_SAFE_HEIGHT;
            s_fb = (uint16_t *)bsp_dma_pool_alloc((size_t)DISP_SAFE_WIDTH * (size_t)DISP_SAFE_HEIGHT * 2U, 4096U);
        }
    }
    if (!s_fb) return;
    if (want_w > 800U) want_w = 800U;
    if (want_h > 1280U) want_h = 1280U;
    s_fb_scale = want_scale;
    s_fb_w = (int)want_w;
    s_fb_h = (int)want_h;
    uint32_t safe_ox = bsp_disp_get_safe_offset_x();
    uint32_t ox = (sw > (uint32_t)s_fb_w) ? (safe_ox + (sw - (uint32_t)s_fb_w) / 2U) : safe_ox;
    uint32_t oy = (sh > (uint32_t)s_fb_h) ? ((sh - (uint32_t)s_fb_h) / 2U) : 0U;
    bsp_disp_layer_config(0, 0, DISP_FMT_RGB565,
                          ox, oy,
                          (uint32_t)s_fb_w, (uint32_t)s_fb_h,
                          (uint32_t)s_fb_w * 2U, s_fb, 255U, false);
    bsp_disp_layer_enable(0, true);
    bsp_disp_layer_enable(1, false);
    bsp_disp_layer_enable(2, false);
    bsp_disp_commit();
}

int bl_ui_width(void)  { return s_fb_w; }
int bl_ui_height(void) { return s_fb_h; }
int bl_ui_scale(void)  { return s_fb_scale; }

const uint16_t *bl_ui_get_fb(int *out_w, int *out_h)
{
    if (out_w) *out_w = s_fb_w;
    if (out_h) *out_h = s_fb_h;
    return s_fb;
}

void bl_ui_init(uint32_t board_rev, uint32_t screen_type, bool swap_br)
{
    (void)bsp_disp_init(board_rev, screen_type, swap_br);
    bind_layer();
    if (s_fb) {
        bl_ui_clear(BL_COL_BG);
    }
    bsp_pwm0_init();
    bsp_pwm0_set_backlight(220);
}

void bl_ui_reinit_display(uint32_t board_rev, uint32_t screen_type, bool swap_br)
{
    (void)bsp_disp_init(board_rev, screen_type, swap_br);
    bind_layer();
    bsp_pwm0_set_backlight(220);
}

void bl_ui_set_swap_br(bool swap_br)
{
    bsp_disp_set_swap_br(swap_br);
}

void bl_ui_clear(uint16_t color)
{
    if (!s_fb) return;
    size_t total = (size_t)s_fb_w * (size_t)s_fb_h;
    for (size_t i = 0; i < total; i++) {
        s_fb[i] = color;
    }
}

void bl_ui_fill_rect(int x, int y, int w, int h, uint16_t color)
{
    if (!s_fb || w <= 0 || h <= 0) return;
    int px0 = x < 0 ? 0 : x;
    int py0 = y < 0 ? 0 : y;
    int px1 = (x + w) > s_fb_w ? s_fb_w : (x + w);
    int py1 = (y + h) > s_fb_h ? s_fb_h : (y + h);
    for (int yy = py0; yy < py1; yy++) {
        uint16_t *row = s_fb + yy * s_fb_w;
        for (int xx = px0; xx < px1; xx++) {
            row[xx] = color;
        }
    }
}

void bl_ui_draw_rect(int x, int y, int w, int h, uint16_t color)
{
    int b = s_fb_scale;
    bl_ui_fill_rect(x, y, w, b, color);
    bl_ui_fill_rect(x, y + h - b, w, b, color);
    bl_ui_fill_rect(x, y, b, h, color);
    bl_ui_fill_rect(x + w - b, y, b, h, color);
}

void bl_ui_draw_card(int x, int y, int w, int h, uint16_t bg, uint16_t border)
{
    bl_ui_fill_rect(x, y, w, h, bg);
    bl_ui_draw_rect(x, y, w, h, border);
}

/* ---------- UTF-8 + 4-bit Anti-Aliased Font Renderer ---------- */
static uint32_t utf8_next(const char **ps)
{
    const uint8_t *p = (const uint8_t *)(*ps);
    uint8_t c0 = p[0];
    if (c0 < 0x80U) {
        *ps += 1;
        return c0;
    }
    if ((c0 & 0xE0U) == 0xC0U && (p[1] & 0xC0U) == 0x80U) {
        *ps += 2;
        return ((uint32_t)(c0 & 0x1FU) << 6) | (uint32_t)(p[1] & 0x3FU);
    }
    if ((c0 & 0xF0U) == 0xE0U && (p[1] & 0xC0U) == 0x80U && (p[2] & 0xC0U) == 0x80U) {
        *ps += 3;
        return ((uint32_t)(c0 & 0x0FU) << 12) |
               ((uint32_t)(p[1] & 0x3FU) << 6) |
               (uint32_t)(p[2] & 0x3FU);
    }
    if ((c0 & 0xF8U) == 0xF0U && (p[1] & 0xC0U) == 0x80U &&
        (p[2] & 0xC0U) == 0x80U && (p[3] & 0xC0U) == 0x80U) {
        *ps += 4;
        return ((uint32_t)(c0 & 0x07U) << 18) |
               ((uint32_t)(p[1] & 0x3FU) << 12) |
               ((uint32_t)(p[2] & 0x3FU) << 6) |
               (uint32_t)(p[3] & 0x3FU);
    }
    *ps += 1;
    return '?';
}

static const bl_glyph_t *find_glyph(const bl_font_t *f, uint32_t cp)
{
    int lo = 0;
    int hi = (int)f->glyph_count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        uint32_t mcp = f->glyphs[mid].cp;
        if (mcp == cp) return &f->glyphs[mid];
        if (mcp < cp) lo = mid + 1;
        else hi = mid - 1;
    }
    return NULL;
}

static inline uint16_t blend_rgb565(uint16_t fg, uint16_t bg, uint8_t a4)
{
    if (a4 == 0U) return bg;
    if (a4 >= 15U) return fg;
    uint32_t fr = (fg >> 11) & 0x1FU;
    uint32_t fg_g = (fg >> 5) & 0x3FU;
    uint32_t fb = fg & 0x1FU;
    uint32_t br = (bg >> 11) & 0x1FU;
    uint32_t bg_g = (bg >> 5) & 0x3FU;
    uint32_t bb = bg & 0x1FU;
    uint32_t inv = 15U - a4;
    uint32_t r = (fr * a4 + br * inv + 7U) / 15U;
    uint32_t g = (fg_g * a4 + bg_g * inv + 7U) / 15U;
    uint32_t b = (fb * a4 + bb * inv + 7U) / 15U;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

static const bl_font_t *pick_font(int scale)
{
    if (s_fb_scale >= 2) {
        return (scale >= 2) ? &g_bl_font_title_2x : &g_bl_font_body_2x;
    }
    return (scale >= 2) ? &g_bl_font_title : &g_bl_font_body;
}

static void draw_glyph(const bl_font_t *f, const bl_glyph_t *g, int x, int y,
                       uint16_t fg, uint16_t bg, bool opaque)
{
    if (!s_fb || !g) return;
    if (opaque && g->adv > 0U) {
        bl_ui_fill_rect(x, y, (int)g->adv, (int)f->line_h, bg);
    }
    if (g->w == 0U || g->h == 0U) return;

    const uint8_t *p = f->bitmap + g->data_off;
    const uint8_t *end = f->bitmap + f->bitmap_len;
    int gw = (int)g->w;
    int total = gw * (int)g->h;
    int gx0 = x + (int)g->xoff;
    int gy0 = y + (int)g->yoff;
    int idx = 0;

    while (idx < total && p < end) {
        uint8_t b = *p++;
        uint8_t a4;
        int run;
        if (b < 0x80U) {
            idx += (int)b + 1;
            continue;
        } else if (b < 0xE9U) {
            uint32_t v = (uint32_t)b - 0x80U;
            run = (int)(v / 15U) + 1;
            a4  = (uint8_t)(v % 15U) + 1U;
        } else {
            a4  = 15U;
            run = (int)(b - 0xE9U) + 8;
        }
        if (idx + run > total) {
            run = total - idx;
        }
        while (run-- > 0) {
            int ry = idx / gw;
            int rx = idx - ry * gw;
            idx++;
            int py = gy0 + ry;
            int px = gx0 + rx;
            if ((unsigned)px < (unsigned)s_fb_w && (unsigned)py < (unsigned)s_fb_h) {
                uint16_t *dst = &s_fb[py * s_fb_w + px];
                *dst = blend_rgb565(fg, opaque ? bg : *dst, a4);
            }
        }
    }
}

int bl_ui_measure_text(const char *s, int scale)
{
    if (!s) return 0;
    const bl_font_t *f = pick_font(scale);
    int w = 0;
    int max_w = 0;
    while (*s) {
        uint32_t cp = utf8_next(&s);
        if (cp == '\n') {
            if (w > max_w) max_w = w;
            w = 0;
            continue;
        }
        const bl_glyph_t *g = find_glyph(f, cp);
        if (!g) g = find_glyph(f, '?');
        w += g ? (int)g->adv : (int)(f->px_size / 2U);
    }
    return (w > max_w) ? w : max_w;
}

static void draw_text_impl(int x, int y, const char *s, uint16_t fg, uint16_t bg, bool opaque, int scale)
{
    if (!s || !s_fb) return;
    const bl_font_t *f = pick_font(scale);
    int cx = x;
    int cy = y;
    while (*s) {
        uint32_t cp = utf8_next(&s);
        if (cp == '\n') {
            cx = x;
            cy += (int)f->line_h;
            continue;
        }
        const bl_glyph_t *g = find_glyph(f, cp);
        if (!g) g = find_glyph(f, '?');
        if (g) {
            draw_glyph(f, g, cx, cy, fg, bg, opaque);
            cx += (int)g->adv;
        } else {
            cx += (int)(f->px_size / 2U);
        }
    }
}

void bl_ui_draw_text(int x, int y, const char *s, uint16_t fg, uint16_t bg, int scale)
{
    draw_text_impl(x, y, s, fg, bg, true, scale);
}

void bl_ui_draw_text_trans(int x, int y, const char *s, uint16_t fg, int scale)
{
    draw_text_impl(x, y, s, fg, 0U, false, scale);
}

void bl_ui_draw_header(const char *title, const char *badge)
{
    const int sc = s_fb_scale;
    const int pad = (s_fb_w >= 760) ? 28 : (12 * sc);
    const int ax = pad - 2 * sc;
    const int tx = ax + 10 * sc;

    bl_ui_fill_rect(0, 0, s_fb_w, 48 * sc, BL_COL_CARD);
    bl_ui_fill_rect(0, 48 * sc, s_fb_w, 2 * sc, BL_COL_CYAN);
    /* Tactical left accent bar */
    bl_ui_fill_rect(ax, 8 * sc, 4 * sc, 32 * sc, BL_COL_AMBER);
    bl_ui_draw_text_trans(tx, 4 * sc, title ? title : "ArkEPass 引导程序", BL_COL_WHITE, 2);
    bl_ui_draw_text_trans(tx, 27 * sc, "STAGE 1.5 // 系统救砖与 A/B 引导", BL_COL_CYAN, 1);
    if (badge && badge[0]) {
        int tw = bl_ui_measure_text(badge, 1);
        int bw = tw + 14 * sc;
        int bh = 21 * sc;
        int bx = s_fb_w - bw - pad;
        int by = (s_fb_w >= 760) ? (14 * sc) : (23 * sc);
        bl_ui_draw_card(bx, by, bw, bh, BL_COL_BG, BL_COL_AMBER);
        bl_ui_draw_text_trans(bx + 7 * sc, by + 2 * sc, badge, BL_COL_AMBER, 1);
    }
}

void bl_ui_draw_footer(const char *hint)
{
    const int sc = s_fb_scale;
    const int pad = (s_fb_w >= 760) ? 28 : (12 * sc);
    bl_ui_fill_rect(0, s_fb_h - 36 * sc, s_fb_w, sc, BL_COL_BORDER);
    bl_ui_fill_rect(0, s_fb_h - 35 * sc, s_fb_w, 35 * sc, BL_COL_CARD);
    bl_ui_draw_text_trans(pad, s_fb_h - 26 * sc,
                          hint ? hint : "KEY1/2: 移动   KEY3: 确认   KEY4: 返回",
                          BL_COL_MUTED, 1);
}

void bl_ui_draw_progress(const char *title, const char *subtitle, int pct, const char *detail)
{
    const int sc = s_fb_scale;
    const int pad = (s_fb_w >= 760) ? 28 : (16 * sc);
    const int cw = s_fb_w - 2 * pad;

    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    bl_ui_clear(BL_COL_BG);
    bl_ui_draw_header(title ? title : "正在刷写固件", "请勿断电");

    bl_ui_draw_card(pad, 150 * sc, cw, 180 * sc, BL_COL_CARD, BL_COL_CYAN);
    bl_ui_draw_text_trans(pad + 14 * sc, 166 * sc, subtitle ? subtitle : "处理中...", BL_COL_WHITE, 2);

    char pb[16];
    snprintf(pb, sizeof(pb), "%3d%%", pct);
    bl_ui_draw_text_trans(pad + 14 * sc, 198 * sc, pb, BL_COL_CYAN, 2);

    int bar_x = pad + 14 * sc, bar_y = 232 * sc, bar_w = cw - 28 * sc, bar_h = 22 * sc;
    int inset = 2 * sc;
    bl_ui_draw_card(bar_x, bar_y, bar_w, bar_h, BL_COL_BG, BL_COL_BORDER);
    int fill = ((bar_w - 2 * inset) * pct) / 100;
    if (fill > 0) {
        bl_ui_fill_rect(bar_x + inset, bar_y + inset, fill, bar_h - 2 * inset, BL_COL_CYAN);
    }
    if (detail && detail[0]) {
        bl_ui_draw_text_trans(pad + 14 * sc, 270 * sc, detail, BL_COL_MUTED, 1);
    }
    bl_ui_draw_footer("刷写与校验期间请勿断开电源或拔线");
    bl_ui_present();
}

void bl_ui_draw_message(const char *title, const char *line1, const char *line2, uint16_t accent)
{
    const int sc = s_fb_scale;
    const int pad = (s_fb_w >= 760) ? 28 : (16 * sc);
    const int cw = s_fb_w - 2 * pad;

    bl_ui_clear(BL_COL_BG);
    bl_ui_draw_header("ArkEPass 引导程序", "提示");
    bl_ui_draw_card(pad, 180 * sc, cw, 136 * sc, BL_COL_CARD, accent);
    bl_ui_draw_text_trans(pad + 14 * sc, 196 * sc, title ? title : "", accent, 2);
    if (line1) bl_ui_draw_text_trans(pad + 14 * sc, 234 * sc, line1, BL_COL_WHITE, 1);
    if (line2) bl_ui_draw_text_trans(pad + 14 * sc, 260 * sc, line2, BL_COL_MUTED, 1);
    bl_ui_draw_footer("按任意键继续...");
    bl_ui_present();
}

void bl_ui_present(void)
{
    /* Framebuffer is allocated in Non-Cacheable DMA pool -> instant DEBE visibility */
    bsp_disp_commit();
}
