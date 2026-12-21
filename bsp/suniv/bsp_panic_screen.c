/*
 * DEBE Visual Panic Screen for ArkEPass FreeRTOS (F1C200s / ARM926EJ-S)
 * Ported from upstream 0033-sun4i-panic-screen.patch.
 *
 * Zero heap allocation, zero scheduler dependency, raw DEBE MMIO only.
 * Probes live DEBE registers to pick the largest enabled >=2bpp layer
 * (skipping DEFE/YUV), paints a 6x10 monochrome panic screen + UART log tail
 * into its framebuffer, cleans ARM926 D-cache, switches the layer to RGB565
 * at (0,0), disables all other layers & HWC, latches REGBUFFCTL, and stops WDT.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "arm926_mem.h"
#include "bsp_disp.h"
#include "bsp_timer.h"
#include "bsp_uart.h"
#include "suniv_regs.h"

#define DEBE_MODCTL          (SUNIV_DEBE_BASE + 0x800)
#define DEBE_DISSIZE         (SUNIV_DEBE_BASE + 0x808)
#define DEBE_LAYSIZE(l)      (SUNIV_DEBE_BASE + 0x810 + 4U * (l))
#define DEBE_LAYCOOR(l)      (SUNIV_DEBE_BASE + 0x820 + 4U * (l))
#define DEBE_LAYLINEWIDTH(l) (SUNIV_DEBE_BASE + 0x840 + 4U * (l))
#define DEBE_LAYFB_L32ADD(l) (SUNIV_DEBE_BASE + 0x850 + 4U * (l))
#define DEBE_LAYFB_H4ADD     (SUNIV_DEBE_BASE + 0x860)
#define DEBE_REGBUFFCTL      (SUNIV_DEBE_BASE + 0x870)
#define DEBE_ATTCTL0(l)      (SUNIV_DEBE_BASE + 0x890 + 4U * (l))
#define DEBE_ATTCTL1(l)      (SUNIV_DEBE_BASE + 0x8A0 + 4U * (l))
#define DEBE_LAY_PALETTE(i)  (SUNIV_DEBE_BASE + 0x1000 + 4U * (i))

#define DEBE_MODCTL_HWC_EN          BIT(16)
#define DEBE_ATT0_VDOEN             BIT(1)
#define DEBE_ATT0_YUVEN             BIT(2)
#define DEBE_ATT0_GLBALPHA_EN       BIT(0)
#define DEBE_ATT0_WORKMOD_PALETTE   (1UL << 22)
#define DEBE_ATT0_WORKMOD_MASK      (3UL << 22)
#define DEBE_ATT1_FBFMT_MASK        (0xFUL << 8)
#define DEBE_ATT1_FBFMT_RGB565      (5UL << 8)

#define WDT_MODE_REG                (SUNIV_WDT_BASE + 0x18)

#define DRAM_PHYS_BASE              0x80000000UL
#define DRAM_PHYS_END               0x84000000UL /* 64 MiB DDR1 on F1C200s */

#define PANIC_FONT_W                6U
#define PANIC_FONT_H                10U
#define PANIC_MAX_COLS              80U
#define PANIC_MAX_ROWS              80U

/* Compact 5x7 ASCII font (0x20..0x7E) rendered in 6x10 cell (1px H-gap, 3px V-gap).
 * Each glyph is 5 columns (LSB=top row, 7 bits used). */
static const uint8_t s_font5x7[95][5] = {
    {0x00,0x00,0x00,0x00,0x00}, /* ' ' */
    {0x00,0x00,0x5F,0x00,0x00}, /* '!' */
    {0x00,0x07,0x00,0x07,0x00}, /* '"' */
    {0x14,0x7F,0x14,0x7F,0x14}, /* '#' */
    {0x24,0x2A,0x7F,0x2A,0x12}, /* '$' */
    {0x23,0x13,0x08,0x64,0x62}, /* '%' */
    {0x36,0x49,0x55,0x22,0x50}, /* '&' */
    {0x00,0x05,0x03,0x00,0x00}, /* ''' */
    {0x00,0x1C,0x22,0x41,0x00}, /* '(' */
    {0x00,0x41,0x22,0x1C,0x00}, /* ')' */
    {0x14,0x08,0x3E,0x08,0x14}, /* '*' */
    {0x08,0x08,0x3E,0x08,0x08}, /* '+' */
    {0x00,0x50,0x30,0x00,0x00}, /* ',' */
    {0x08,0x08,0x08,0x08,0x08}, /* '-' */
    {0x00,0x60,0x60,0x00,0x00}, /* '.' */
    {0x20,0x10,0x08,0x04,0x02}, /* '/' */
    {0x3E,0x51,0x49,0x45,0x3E}, /* '0' */
    {0x00,0x42,0x7F,0x40,0x00}, /* '1' */
    {0x42,0x61,0x51,0x49,0x46}, /* '2' */
    {0x21,0x41,0x45,0x4B,0x31}, /* '3' */
    {0x18,0x14,0x12,0x7F,0x10}, /* '4' */
    {0x27,0x45,0x45,0x45,0x39}, /* '5' */
    {0x3C,0x4A,0x49,0x49,0x30}, /* '6' */
    {0x01,0x71,0x09,0x05,0x03}, /* '7' */
    {0x36,0x49,0x49,0x49,0x36}, /* '8' */
    {0x06,0x49,0x49,0x29,0x1E}, /* '9' */
    {0x00,0x36,0x36,0x00,0x00}, /* ':' */
    {0x00,0x56,0x36,0x00,0x00}, /* ';' */
    {0x08,0x14,0x22,0x41,0x00}, /* '<' */
    {0x14,0x14,0x14,0x14,0x14}, /* '=' */
    {0x00,0x41,0x22,0x14,0x08}, /* '>' */
    {0x02,0x01,0x51,0x09,0x06}, /* '?' */
    {0x32,0x49,0x79,0x41,0x3E}, /* '@' */
    {0x7E,0x11,0x11,0x11,0x7E}, /* 'A' */
    {0x7F,0x49,0x49,0x49,0x36}, /* 'B' */
    {0x3E,0x41,0x41,0x41,0x22}, /* 'C' */
    {0x7F,0x41,0x41,0x22,0x1C}, /* 'D' */
    {0x7F,0x49,0x49,0x49,0x41}, /* 'E' */
    {0x7F,0x09,0x09,0x09,0x01}, /* 'F' */
    {0x3E,0x41,0x49,0x49,0x7A}, /* 'G' */
    {0x7F,0x08,0x08,0x08,0x7F}, /* 'H' */
    {0x00,0x41,0x7F,0x41,0x00}, /* 'I' */
    {0x20,0x40,0x41,0x3F,0x01}, /* 'J' */
    {0x7F,0x08,0x14,0x22,0x41}, /* 'K' */
    {0x7F,0x40,0x40,0x40,0x40}, /* 'L' */
    {0x7F,0x02,0x0C,0x02,0x7F}, /* 'M' */
    {0x7F,0x04,0x08,0x10,0x7F}, /* 'N' */
    {0x3E,0x41,0x41,0x41,0x3E}, /* 'O' */
    {0x7F,0x09,0x09,0x09,0x06}, /* 'P' */
    {0x3E,0x41,0x51,0x21,0x5E}, /* 'Q' */
    {0x7F,0x09,0x19,0x29,0x46}, /* 'R' */
    {0x46,0x49,0x49,0x49,0x31}, /* 'S' */
    {0x01,0x01,0x7F,0x01,0x01}, /* 'T' */
    {0x3F,0x40,0x40,0x40,0x3F}, /* 'U' */
    {0x1F,0x20,0x40,0x20,0x1F}, /* 'V' */
    {0x3F,0x40,0x38,0x40,0x3F}, /* 'W' */
    {0x63,0x14,0x08,0x14,0x63}, /* 'X' */
    {0x07,0x08,0x70,0x08,0x07}, /* 'Y' */
    {0x61,0x51,0x49,0x45,0x43}, /* 'Z' */
    {0x00,0x7F,0x41,0x41,0x00}, /* '[' */
    {0x02,0x04,0x08,0x10,0x20}, /* '\' */
    {0x00,0x41,0x41,0x7F,0x00}, /* ']' */
    {0x04,0x02,0x01,0x02,0x04}, /* '^' */
    {0x40,0x40,0x40,0x40,0x40}, /* '_' */
    {0x00,0x01,0x02,0x04,0x00}, /* '`' */
    {0x20,0x54,0x54,0x54,0x78}, /* 'a' */
    {0x7F,0x48,0x44,0x44,0x38}, /* 'b' */
    {0x38,0x44,0x44,0x44,0x20}, /* 'c' */
    {0x38,0x44,0x44,0x48,0x7F}, /* 'd' */
    {0x38,0x54,0x54,0x54,0x18}, /* 'e' */
    {0x08,0x7E,0x09,0x01,0x02}, /* 'f' */
    {0x0C,0x52,0x52,0x52,0x3E}, /* 'g' */
    {0x7F,0x08,0x04,0x04,0x78}, /* 'h' */
    {0x00,0x44,0x7D,0x40,0x00}, /* 'i' */
    {0x20,0x40,0x44,0x3D,0x00}, /* 'j' */
    {0x7F,0x10,0x28,0x44,0x00}, /* 'k' */
    {0x00,0x41,0x7F,0x40,0x00}, /* 'l' */
    {0x7C,0x04,0x18,0x04,0x78}, /* 'm' */
    {0x7C,0x08,0x04,0x04,0x78}, /* 'n' */
    {0x38,0x44,0x44,0x44,0x38}, /* 'o' */
    {0x7C,0x14,0x14,0x14,0x08}, /* 'p' */
    {0x08,0x14,0x14,0x18,0x7C}, /* 'q' */
    {0x7C,0x08,0x04,0x04,0x08}, /* 'r' */
    {0x48,0x54,0x54,0x54,0x20}, /* 's' */
    {0x04,0x3F,0x44,0x40,0x20}, /* 't' */
    {0x3C,0x40,0x40,0x20,0x7C}, /* 'u' */
    {0x1C,0x20,0x40,0x20,0x1C}, /* 'v' */
    {0x3C,0x40,0x30,0x40,0x3C}, /* 'w' */
    {0x44,0x28,0x10,0x28,0x44}, /* 'x' */
    {0x0C,0x50,0x50,0x50,0x3C}, /* 'y' */
    {0x44,0x64,0x54,0x4C,0x44}, /* 'z' */
    {0x00,0x08,0x36,0x41,0x00}, /* '{' */
    {0x00,0x00,0x7F,0x00,0x00}, /* '|' */
    {0x00,0x41,0x36,0x08,0x00}, /* '}' */
    {0x10,0x08,0x08,0x10,0x08}, /* '~' */
};

static const char *const s_panic_logo[7] = {
    "     .--.",
    "    |o_o |",
    "    |:_/ |",
    "   //   \\ \\",
    "  (|     | )",
    " /'\\_   _/`\\",
    " \\___)=(___/",
};

typedef struct {
    uint8_t *va;
    int32_t  pitch;
    uint32_t width;
    uint32_t height;
    uint32_t bpp;
    int      layer;
} panic_canvas_t;

static char s_panic_log_buf[4096];
static char s_panic_lines[PANIC_MAX_ROWS][PANIC_MAX_COLS + 1U];
static uint32_t s_panic_nlines = 0;

static unsigned int fmt_bpp(uint32_t attr1)
{
    uint32_t f = (attr1 >> 8) & 0xFU;
    if (f >= 4U && f <= 8U) return 2U;
    if (f == 12U || f == 13U) return 2U;
    if (f == 11U) return 3U;
    if (f == 9U || f == 10U) return 4U;
    return 1U;
}

static bool is_dram_addr(uintptr_t addr)
{
    uintptr_t dram_mib = (g_arm926_dram_mib >= 32U) ? (uintptr_t)g_arm926_dram_mib : 64U;
    return (addr >= DRAM_PHYS_BASE && addr < (DRAM_PHYS_BASE + (dram_mib << 20)));
}

static bool panic_probe_canvas(panic_canvas_t *cv)
{
    uint32_t modctl = REG32(DEBE_MODCTL);
    uint32_t h4add = REG32(DEBE_LAYFB_H4ADD);
    uint32_t dissize = REG32(DEBE_DISSIZE);
    uint32_t disp_w = (dissize & 0xFFFFU) + 1U;
    uint32_t disp_h = ((dissize >> 16) & 0xFFFFU) + 1U;

    int best = -1, best_c8 = -1;
    uint32_t best_area = 0, best_c8_area = 0;
    uint32_t best_bpp = 0;

    for (int l = 0; l < 4; l++) {
        if (!(modctl & BIT(8 + l))) {
            continue;
        }
        uint32_t attr0 = REG32(DEBE_ATTCTL0(l));
        if (attr0 & (DEBE_ATT0_VDOEN | DEBE_ATT0_YUVEN)) {
            continue;
        }
        uint32_t laysize = REG32(DEBE_LAYSIZE(l));
        uint32_t lw = (laysize & 0x1FFFU) + 1U;
        uint32_t lh = ((laysize >> 16) & 0x1FFFU) + 1U;
        uint32_t area = lw * lh;

        if ((attr0 & DEBE_ATT0_WORKMOD_MASK) == DEBE_ATT0_WORKMOD_PALETTE) {
            if (area > best_c8_area) {
                best_c8_area = area;
                best_c8 = l;
            }
            continue;
        }

        uint32_t bpp = fmt_bpp(REG32(DEBE_ATTCTL1(l)));
        if (bpp < 2U) {
            continue;
        }
        if (area > best_area || (area == best_area && bpp > best_bpp)) {
            best_area = area;
            best_bpp = bpp;
            best = l;
        }
    }

    cv->bpp = 2U;
    if (best < 0) {
        if (best_c8 < 0) {
            return false;
        }
        best = best_c8;
        cv->bpp = 1U;
    }

    uint32_t laysize = REG32(DEBE_LAYSIZE(best));
    uint32_t lo = REG32(DEBE_LAYFB_L32ADD(best));
    int32_t linewidth = (int32_t)REG32(DEBE_LAYLINEWIDTH(best));

    cv->layer = best;
    cv->width = (laysize & 0x1FFFU) + 1U;
    cv->height = ((laysize >> 16) & 0x1FFFU) + 1U;
    if (cv->width > disp_w) cv->width = disp_w;
    if (cv->height > disp_h) cv->height = disp_h;

    uint32_t bus_addr = (lo >> 3) | (((h4add >> (best * 8)) & 0xFU) << 29);
    uintptr_t phys = is_dram_addr(bus_addr + DRAM_PHYS_BASE) ? (bus_addr + DRAM_PHYS_BASE) : (uintptr_t)bus_addr;
    int32_t old_pitch = linewidth / 8;
    int32_t pitch = (cv->bpp == 1U) ? old_pitch : (int32_t)(cv->width * cv->bpp);
    if (cv->bpp == 2U && old_pitch < 0) {
        pitch = -pitch;
    }

    int32_t abs_old = (old_pitch < 0) ? -old_pitch : old_pitch;
    int32_t abs_new = (pitch < 0) ? -pitch : pitch;
    if (cv->width == 0U || cv->height == 0U ||
        abs_old < (int32_t)(cv->width * cv->bpp) || abs_old < abs_new) {
        return false;
    }

    uintptr_t last_row = phys + (intptr_t)(cv->height - 1U) * (intptr_t)pitch;
    if (!is_dram_addr(phys) || !is_dram_addr(last_row)) {
        return false;
    }

    cv->va = (uint8_t *)phys;
    cv->pitch = pitch;
    return true;
}

static void panic_hline(const panic_canvas_t *cv, uint32_t x, uint32_t y, uint32_t w, uint32_t color)
{
    uint8_t *row = cv->va + (intptr_t)y * (intptr_t)cv->pitch;
    if (cv->bpp == 1U) {
        memset(row + x, (int)(color & 0xFFU), w);
    } else {
        uint16_t *p = (uint16_t *)row;
        for (uint32_t i = 0; i < w; i++) {
            p[x + i] = (uint16_t)color;
        }
    }
}

static void panic_fill(const panic_canvas_t *cv, uint32_t color)
{
    for (uint32_t y = 0; y < cv->height; y++) {
        panic_hline(cv, 0, y, cv->width, color);
    }
}

static uint32_t panic_scale(const panic_canvas_t *cv)
{
    return (cv && cv->width >= 640U && cv->height >= 1000U) ? 2U : 1U;
}

static void panic_char(const panic_canvas_t *cv, uint32_t cx, uint32_t cy,
                       char ch, uint32_t fg, uint32_t bg)
{
    uint32_t sc = panic_scale(cv);
    uint8_t c = (uint8_t)ch;
    const uint8_t *glyph = (c >= 0x20U && c <= 0x7EU) ? s_font5x7[c - 0x20U] : s_font5x7[0];
    uint32_t cell_w = PANIC_FONT_W * sc;
    uint32_t cell_h = PANIC_FONT_H * sc;
    uint32_t ox = cx * cell_w;
    uint32_t oy = cy * cell_h;

    for (uint32_t row = 0; row < PANIC_FONT_H; row++) {
        for (uint32_t sy = 0; sy < sc; sy++) {
            uint32_t py = oy + row * sc + sy;
            if (py >= cv->height) continue;
            uint8_t *line = cv->va + (intptr_t)py * (intptr_t)cv->pitch;
            for (uint32_t col = 0; col < PANIC_FONT_W; col++) {
                bool on = (row >= 1U && row <= 7U && col < 5U) &&
                          ((glyph[col] & (1U << (row - 1U))) != 0U);
                uint32_t px = on ? fg : bg;
                for (uint32_t sx = 0; sx < sc; sx++) {
                    uint32_t x = ox + col * sc + sx;
                    if (x >= cv->width) continue;
                    if (cv->bpp == 1U) {
                        line[x] = (uint8_t)px;
                    } else {
                        ((uint16_t *)line)[x] = (uint16_t)px;
                    }
                }
            }
        }
    }
}

static void panic_puts(const panic_canvas_t *cv, uint32_t cx, uint32_t cy,
                       const char *s, uint32_t cols, uint32_t fg, uint32_t bg)
{
    if (!s) {
        return;
    }
    while (*s && cx < cols) {
        panic_char(cv, cx++, cy, *s++, fg, bg);
    }
}

static void panic_stage_logs(uint32_t cols)
{
    if (cols > PANIC_MAX_COLS) {
        cols = PANIC_MAX_COLS;
    }
    s_panic_nlines = 0;
    size_t len = bsp_log_ring_copy_tail(s_panic_log_buf, sizeof(s_panic_log_buf));
    size_t pos = 0;
    while (pos < len) {
        size_t start = pos;
        while (pos < len && s_panic_log_buf[pos] != '\n') {
            pos++;
        }
        size_t llen = pos - start;
        if (pos < len && s_panic_log_buf[pos] == '\n') {
            pos++;
        }
        if (llen == 0U) {
            continue;
        }
        size_t off = 0;
        while (off < llen) {
            size_t n = llen - off;
            if (n > cols) n = cols;
            char *dst = s_panic_lines[s_panic_nlines % PANIC_MAX_ROWS];
            memcpy(dst, s_panic_log_buf + start + off, n);
            dst[n] = '\0';
            s_panic_nlines++;
            off += n;
        }
    }
}

static void arm926_clean_dcache_all(void)
{
    uint32_t zero = 0;
    __asm volatile (
        "1: mrc p15, 0, r15, c7, c10, 3\n"
        "   bne 1b\n"
        "   mcr p15, 0, %0, c7, c10, 4\n"
        :: "r"(zero) : "memory", "cc");
}

static void panic_render_to_canvas(const panic_canvas_t *cv,
                                   const char *title, const char *detail)
{
    uint32_t sc = panic_scale(cv);
    uint32_t cell_w = PANIC_FONT_W * sc;
    uint32_t cell_h = PANIC_FONT_H * sc;
    uint32_t cols = cv->width / cell_w;
    uint32_t rows = cv->height / cell_h;
    if (cols == 0U || rows < 4U) {
        return;
    }
    if (cols > PANIC_MAX_COLS) cols = PANIC_MAX_COLS;
    if (rows > PANIC_MAX_ROWS) rows = PANIC_MAX_ROWS;

    uint32_t fg = 0xFFFFU, bg = 0x0000U, accent = 0xF800U;
    if (cv->bpp == 1U) {
        uint32_t best_dark = 0xFFFFFFFFU, best_light = 0U;
        bg = 0U; fg = 255U;
        for (uint32_t i = 0; i < 256U; i++) {
            uint32_t argb = REG32(DEBE_LAY_PALETTE(i));
            uint32_t lum = ((argb >> 16) & 0xFFU) + ((argb >> 8) & 0xFFU) * 2U + (argb & 0xFFU);
            if (lum < best_dark) { best_dark = lum; bg = i; }
            if (lum >= best_light) { best_light = lum; fg = i; }
        }
        accent = fg;
    }

    panic_fill(cv, bg);
    for (uint32_t i = 0; i < cell_h; i++) {
        panic_hline(cv, 0, i, cv->width, accent);
    }
    panic_puts(cv, 1, 0, title ? title : "ARKEPASS RTOS PANIC",
               cols, (accent == fg) ? bg : fg, accent);

    bool show_logo = (cols >= 32U && rows >= 12U);
    uint32_t top = 1U;
    if (show_logo) {
        for (uint32_t i = 0; i < 7U; i++) {
            panic_puts(cv, 1U, top + i, s_panic_logo[i], cols, fg, bg);
        }
        top += 7U;
    }

    uint32_t xinfo = show_logo ? 14U : 0U;
    uint32_t yinfo = show_logo ? 2U : 1U;
    char line[80];
    panic_puts(cv, xinfo, yinfo++, "ArkEPass FreeRTOS (F1C200s)", cols, fg, bg);
    snprintf(line, sizeof(line), "DEBE L%d %ux%u %ubpp",
             cv->layer, (unsigned)cv->width, (unsigned)cv->height, (unsigned)(cv->bpp * 8U));
    panic_puts(cv, xinfo, yinfo++, line, cols, fg, bg);
    if (detail && detail[0]) {
        panic_puts(cv, xinfo, yinfo++, detail, cols, accent, bg);
    }
    panic_puts(cv, xinfo, yinfo++, "Press 'r' on UART0 or power-cycle", cols, fg, bg);
    if (yinfo > top) top = yinfo;
    top++;
    if (top >= rows) {
        return;
    }

    panic_stage_logs(cols);
    uint32_t avail = rows - top;
    uint32_t first = (s_panic_nlines > avail) ? (s_panic_nlines - avail) : 0U;
    for (uint32_t i = first; i < s_panic_nlines; i++) {
        const char *ln = s_panic_lines[i % PANIC_MAX_ROWS];
        panic_puts(cv, 0, top + (i - first), ln, cols, fg, bg);
    }
}

void bsp_disp_panic_screen(const char *title, const char *detail)
{
    /* Stop hardware watchdog immediately so the panic screen stays readable */
    REG32(WDT_MODE_REG) = 0U;

    panic_canvas_t cv;
    if (!panic_probe_canvas(&cv)) {
        return;
    }

    panic_render_to_canvas(&cv, title, detail);
    arm926_clean_dcache_all();

    if (cv.bpp == 2U) {
        uint32_t attr0 = REG32(DEBE_ATTCTL0(cv.layer));
        uint32_t attr1 = REG32(DEBE_ATTCTL1(cv.layer));
        attr0 &= ~(DEBE_ATT0_WORKMOD_MASK | DEBE_ATT0_GLBALPHA_EN |
                   DEBE_ATT0_YUVEN | DEBE_ATT0_VDOEN);
        attr1 = (attr1 & ~DEBE_ATT1_FBFMT_MASK) | DEBE_ATT1_FBFMT_RGB565;
        REG32(DEBE_ATTCTL0(cv.layer)) = attr0;
        REG32(DEBE_ATTCTL1(cv.layer)) = attr1;
        REG32(DEBE_LAYLINEWIDTH(cv.layer)) = (uint32_t)(cv.pitch * 8);
    }

    REG32(DEBE_LAYCOOR(cv.layer)) = 0U;
    REG32(DEBE_LAYSIZE(cv.layer)) = ((cv.height - 1U) << 16) | (cv.width - 1U);

    uint32_t modctl = REG32(DEBE_MODCTL);
    modctl &= ~(DEBE_MODCTL_HWC_EN | BIT(8) | BIT(9) | BIT(10) | BIT(11));
    modctl |= BIT(8 + cv.layer) | BIT(0) | BIT(1);
    REG32(DEBE_MODCTL) = modctl;
    REG32(DEBE_REGBUFFCTL) = BIT(1) | BIT(0);
}

void bsp_disp_panic_preview(uint32_t duration_ms)
{
    /* Non-destructive live preview: snapshots DEBE regs, paints panic onto Layer 2,
     * waits duration_ms, then restores original DEBE state cleanly. */
    uint32_t saved_modctl = REG32(DEBE_MODCTL);
    uint32_t saved_coor[4], saved_size[4], saved_att0[4], saved_att1[4], saved_lw[4];
    for (int l = 0; l < 4; l++) {
        saved_coor[l] = REG32(DEBE_LAYCOOR(l));
        saved_size[l] = REG32(DEBE_LAYSIZE(l));
        saved_att0[l] = REG32(DEBE_ATTCTL0(l));
        saved_att1[l] = REG32(DEBE_ATTCTL1(l));
        saved_lw[l]   = REG32(DEBE_LAYLINEWIDTH(l));
    }

    panic_canvas_t cv;
    if (!panic_probe_canvas(&cv)) {
        printf("[panic] preview failed: no suitable DEBE layer\n");
        return;
    }

    panic_render_to_canvas(&cv, "ARKEPASS PANIC PREVIEW", "CLI self-test (auto-restoring)");
    arm926_clean_dcache_all();

    if (cv.bpp == 2U) {
        uint32_t attr0 = saved_att0[cv.layer] &
            ~(DEBE_ATT0_WORKMOD_MASK | DEBE_ATT0_GLBALPHA_EN | DEBE_ATT0_YUVEN | DEBE_ATT0_VDOEN);
        uint32_t attr1 = (saved_att1[cv.layer] & ~DEBE_ATT1_FBFMT_MASK) | DEBE_ATT1_FBFMT_RGB565;
        REG32(DEBE_ATTCTL0(cv.layer)) = attr0;
        REG32(DEBE_ATTCTL1(cv.layer)) = attr1;
        REG32(DEBE_LAYLINEWIDTH(cv.layer)) = (uint32_t)(cv.pitch * 8);
    }
    REG32(DEBE_LAYCOOR(cv.layer)) = 0U;
    REG32(DEBE_LAYSIZE(cv.layer)) = ((cv.height - 1U) << 16) | (cv.width - 1U);
    REG32(DEBE_MODCTL) = (saved_modctl & ~(DEBE_MODCTL_HWC_EN | BIT(8) | BIT(9) | BIT(10) | BIT(11))) |
                         BIT(8 + cv.layer) | BIT(0) | BIT(1);
    REG32(DEBE_REGBUFFCTL) = BIT(1) | BIT(0);

    bsp_mdelay(duration_ms ? duration_ms : 2000U);

    for (int l = 0; l < 4; l++) {
        REG32(DEBE_LAYCOOR(l))      = saved_coor[l];
        REG32(DEBE_LAYSIZE(l))      = saved_size[l];
        REG32(DEBE_ATTCTL0(l))      = saved_att0[l];
        REG32(DEBE_ATTCTL1(l))      = saved_att1[l];
        REG32(DEBE_LAYLINEWIDTH(l)) = saved_lw[l];
    }
    REG32(DEBE_MODCTL) = saved_modctl;
    REG32(DEBE_REGBUFFCTL) = BIT(1) | BIT(0);
}
