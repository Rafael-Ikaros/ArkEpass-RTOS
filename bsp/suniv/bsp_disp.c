#include <stddef.h>
#include <string.h>
#include "bsp_disp.h"

/* ---------- Pure 64x64 1bpp HWC Battery Bitmap Renderer (host-testable) ---------- */
/* Ported from upstream 0022-sun4i-backend-hwc-battery-overlay.patch */
#define BAT_HWC_GLYPH_PCT 10
#define BAT_HWC_GLYPH_C   11
#define BAT_HWC_GLYPH_H   12
#define BAT_HWC_GLYPH_R   13
#define BAT_HWC_GLYPH_G   14

static const uint8_t s_bat_hwc_font[15][8] = {
    { 0x3E, 0x63, 0x73, 0x7B, 0x6F, 0x67, 0x3E, 0x00 }, /* 0 */
    { 0x0C, 0x0E, 0x0C, 0x0C, 0x0C, 0x0C, 0x3F, 0x00 }, /* 1 */
    { 0x1E, 0x33, 0x30, 0x1C, 0x06, 0x33, 0x3F, 0x00 }, /* 2 */
    { 0x1E, 0x33, 0x30, 0x1C, 0x30, 0x33, 0x1E, 0x00 }, /* 3 */
    { 0x38, 0x3C, 0x36, 0x33, 0x7F, 0x30, 0x78, 0x00 }, /* 4 */
    { 0x3F, 0x03, 0x1F, 0x30, 0x30, 0x33, 0x1E, 0x00 }, /* 5 */
    { 0x1C, 0x06, 0x03, 0x1F, 0x33, 0x33, 0x1E, 0x00 }, /* 6 */
    { 0x3F, 0x33, 0x30, 0x18, 0x0C, 0x0C, 0x0C, 0x00 }, /* 7 */
    { 0x1E, 0x33, 0x33, 0x1E, 0x33, 0x33, 0x1E, 0x00 }, /* 8 */
    { 0x1E, 0x33, 0x33, 0x3E, 0x30, 0x18, 0x0E, 0x00 }, /* 9 */
    { 0x43, 0x23, 0x10, 0x08, 0x04, 0x62, 0x61, 0x00 }, /* % */
    { 0x3C, 0x66, 0x03, 0x03, 0x03, 0x66, 0x3C, 0x00 }, /* C */
    { 0x33, 0x33, 0x33, 0x3F, 0x33, 0x33, 0x33, 0x00 }, /* H */
    { 0x3F, 0x66, 0x66, 0x3E, 0x36, 0x66, 0x67, 0x00 }, /* R */
    { 0x3C, 0x66, 0x03, 0x73, 0x63, 0x66, 0x3C, 0x00 }, /* G */
};

static inline void hwc_px(uint32_t *pat, int x, int y, bool on)
{
    if (x < 0 || x >= (int)DISP_HWC_W || y < 0 || y >= (int)DISP_HWC_H) {
        return;
    }
    if (on) {
        pat[y * 2 + (x >> 5)] |= 1U << (x & 31);
    } else {
        pat[y * 2 + (x >> 5)] &= ~(1U << (x & 31));
    }
}

static void hwc_hline(uint32_t *pat, int x0, int x1, int y)
{
    for (; x0 <= x1; x0++) {
        hwc_px(pat, x0, y, true);
    }
}

static void hwc_vline(uint32_t *pat, int y0, int y1, int x)
{
    for (; y0 <= y1; y0++) {
        hwc_px(pat, x, y0, true);
    }
}

static void hwc_fillrect(uint32_t *pat, int x0, int y0, int x1, int y1)
{
    for (int y = y0; y <= y1; y++) {
        hwc_hline(pat, x0, x1, y);
    }
}

static void hwc_glyph(uint32_t *pat, int idx, int ox, int oy, int scale)
{
    const uint8_t *g = s_bat_hwc_font[idx];
    for (int r = 0; r < 8; r++) {
        for (int c = 0; c < 8; c++) {
            if (g[r] & (1U << c)) {
                for (int j = 0; j < scale; j++) {
                    for (int i = 0; i < scale; i++) {
                        hwc_px(pat, ox + c * scale + i, oy + r * scale + j, true);
                    }
                }
            }
        }
    }
}

static void hwc_bolt(uint32_t *pat, int bx0, int by0, int bx1)
{
    static const int8_t span[12][2] = {
        {  0, 4 }, { -1, 3 }, { -2, 2 }, { -3, 1 },
        { -4, 4 },
        { -2, 2 }, { -3, 1 }, { -4, 0 },
        { -4, 4 },
        { -1, 3 }, { -2, 2 }, { -3, 1 },
    };
    int cx = (bx0 + bx1) / 2;
    int ty = by0 + 3;
    for (int i = 0; i < 12; i++) {
        hwc_fillrect(pat, cx + span[i][0], ty + i, cx + span[i][1], ty + i);
    }
}

void bsp_hwc_battery_render_bitmap(uint32_t pat[DISP_HWC_WORDS],
                                   int percent, bool charging,
                                   bool show_percent, bool yflip)
{
    if (!pat) {
        return;
    }
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;

    const int bx0 = 4, by0 = 4, bx1 = 54, by1 = 30;
    uint8_t g[4];
    int n = 0;

    memset(pat, 0, DISP_HWC_WORDS * sizeof(uint32_t));

    /* Battery body outline + positive terminal nub */
    hwc_hline(pat, bx0, bx1, by0);
    hwc_hline(pat, bx0, bx1, by1);
    hwc_vline(pat, by0, by1, bx0);
    hwc_vline(pat, by0, by1, bx1);
    hwc_fillrect(pat, bx1 + 1, by0 + 8, bx1 + 4, by1 - 8);

    if (charging) {
        hwc_bolt(pat, bx0, by0, bx1);
    } else {
        int fillw = ((bx1 - bx0 - 5) * percent) / 100;
        if (fillw > 0) {
            hwc_fillrect(pat, bx0 + 3, by0 + 3, bx0 + 3 + fillw, by1 - 3);
        }
    }

    if (charging && !show_percent) {
        g[n++] = BAT_HWC_GLYPH_C;
        g[n++] = BAT_HWC_GLYPH_H;
        g[n++] = BAT_HWC_GLYPH_R;
        g[n++] = BAT_HWC_GLYPH_G;
    } else if (show_percent) {
        if (percent >= 100) {
            g[n++] = 1; g[n++] = 0; g[n++] = 0;
        } else if (percent >= 10) {
            g[n++] = (uint8_t)(percent / 10);
            g[n++] = (uint8_t)(percent % 10);
        } else {
            g[n++] = (uint8_t)(percent % 10);
        }
        g[n++] = BAT_HWC_GLYPH_PCT;
    }

    if (n > 0) {
        int nx = ((int)DISP_HWC_W - n * 16) / 2;
        if (nx < 0) nx = 0;
        for (int i = 0; i < n; i++) {
            hwc_glyph(pat, g[i], nx + i * 16, 34, 2);
        }
    }

    if (yflip) {
        for (uint32_t r = 0; r < DISP_HWC_H / 2U; r++) {
            uint32_t t0 = pat[r * 2U];
            uint32_t t1 = pat[r * 2U + 1U];
            uint32_t m = (DISP_HWC_H - 1U - r) * 2U;
            pat[r * 2U]      = pat[m];
            pat[r * 2U + 1U] = pat[m + 1U];
            pat[m]           = t0;
            pat[m + 1U]      = t1;
        }
    }
}

/* ---------- Pure ST12 Right Black-Bar Detector & Cover Crop (host-testable) ---------- */
static inline uint8_t st12_luma_at(const uint8_t *y_plane, uint32_t tiles_x, uint32_t x, uint32_t y)
{
    uint32_t tile_idx = (y >> 5) * tiles_x + (x >> 5);
    return y_plane[(tile_idx << 10) + ((y & 31U) << 5) + (x & 31U)];
}

uint32_t bsp_disp_detect_st12_right_bar(const uint8_t *y_plane,
                                        uint32_t src_w, uint32_t src_h,
                                        uint32_t tiled_stride)
{
    if (!y_plane || src_w < 64U || src_h < 64U ||
        tiled_stride < 32U || (tiled_stride & 31U) != 0U || src_w > tiled_stride) {
        return src_w;
    }

    uint32_t tiles_x = tiled_stride >> 5;

    /* 1. Verify frame is bright enough (avoid misclassifying black fade-in frames). */
    uint32_t max_y = 0U;
    uint32_t bright_cnt = 0U;
    uint32_t x_lo = src_w / 8U;
    uint32_t x_hi = (src_w * 3U) / 4U;
    if (x_hi <= x_lo) {
        x_lo = 0U;
        x_hi = src_w;
    }
    for (uint32_t r = 0U; r < 16U; r++) {
        uint32_t y = ((r * 2U + 1U) * src_h) / 32U;
        for (uint32_t c = 0U; c < 16U; c++) {
            uint32_t x = x_lo + ((c * (x_hi - x_lo)) / 16U);
            uint8_t luma = st12_luma_at(y_plane, tiles_x, x, y);
            if (luma > max_y) max_y = luma;
            if (luma >= 36U) bright_cnt++;
        }
    }
    if (max_y < 40U || bright_cnt < 16U) {
        return 0U; /* Dark/fade-in frame: defer detection to a later frame */
    }

    /* 2. Scan contiguous solid-black columns from the right edge inward (max 1/6 width). */
    uint32_t max_crop = src_w / 6U;
    uint32_t min_x = src_w - max_crop;
    uint32_t bar_w = 0U;
    for (uint32_t step = 0U; step < max_crop; step++) {
        uint32_t x = src_w - 1U - step;
        if (x < min_x) {
            break;
        }
        bool col_black = true;
        for (uint32_t r = 0U; r < 32U; r++) {
            uint32_t y = ((r * 2U + 1U) * src_h) / 64U;
            if (st12_luma_at(y_plane, tiles_x, x, y) > 24U) {
                col_black = false;
                break;
            }
        }
        if (!col_black) {
            break;
        }
        bar_w++;
    }

    /* Snap known Arknights Pass legacy widths (384->360, 768->720) to absorb 1-2px ringing. */
    if (src_w == 384U && bar_w >= 20U && bar_w <= 28U) {
        return 360U;
    }
    if (src_w == 768U && bar_w >= 42U && bar_w <= 54U) {
        return 720U;
    }
    if (bar_w >= 16U) {
        uint32_t active = (src_w - bar_w + 1U) & ~1U;
        if (active >= 32U && active < src_w) {
            return active;
        }
    }
    return src_w;
}

void bsp_disp_calc_cover_crop(uint32_t src_w, uint32_t src_h,
                              uint32_t dst_w, uint32_t dst_h,
                              uint32_t *out_cx, uint32_t *out_cy,
                              uint32_t *out_cw, uint32_t *out_ch)
{
    uint32_t cx = 0U, cy = 0U, cw = src_w, ch = src_h;
    if (src_w >= 16U && src_h >= 16U && dst_w > 0U && dst_h > 0U) {
        uint64_t lhs = (uint64_t)src_w * (uint64_t)dst_h;
        uint64_t rhs = (uint64_t)dst_w * (uint64_t)src_h;
        if (lhs > rhs) {
            /* Source is wider than destination aspect: center-crop horizontally */
            cw = (uint32_t)((rhs + dst_h / 2U) / dst_h);
            cw &= ~1U;
            if (cw < 16U) cw = 16U;
            if (cw > src_w) cw = src_w;
            cx = ((src_w - cw) / 2U) & ~1U;
        } else if (lhs < rhs) {
            /* Source is taller than destination aspect: center-crop vertically */
            ch = (uint32_t)((lhs + dst_w / 2U) / dst_w);
            ch &= ~1U;
            if (ch < 16U) ch = 16U;
            if (ch > src_h) ch = src_h;
            cy = ((src_h - ch) / 2U) & ~1U;
        }
    }
    if (out_cx) *out_cx = cx;
    if (out_cy) *out_cy = cy;
    if (out_cw) *out_cw = cw;
    if (out_ch) *out_ch = ch;
}

#ifndef EPASS_HOST_TEST

#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"
#include "bsp_ccu.h"
#ifndef EPASS_BOOTLOADER_BUILD
#include "bsp_cedrus.h"
#endif
#include "bsp_dma_pool.h"
#include "bsp_intc.h"
#include "bsp_timer.h"
#include "suniv_regs.h"

/* CCU registers */
#define CCU_PLL_VIDEO_CTRL      (SUNIV_CCU_BASE + 0x010)
#define CCU_BUS_CLK_GATING1     (SUNIV_CCU_BASE + 0x064)
#define CCU_BUS_CLK_GATING2     (SUNIV_CCU_BASE + 0x068)
#define CCU_DRAM_CLK_GATE       (SUNIV_CCU_BASE + 0x100)
#define CCU_DE_BE_CLK           (SUNIV_CCU_BASE + 0x104)
#define CCU_DE_FE_CLK           (SUNIV_CCU_BASE + 0x10C)
#define CCU_LCD_CH0_CLK         (SUNIV_CCU_BASE + 0x118)
#define CCU_BUS_SOFT_RST1       (SUNIV_CCU_BASE + 0x2C4)

/* PIO Port A (idx 0 -> +0x00), Port D (idx 3 -> +0x6C) & Port E (idx 4 -> +0x90) */
#define PIO_PA_CFG0             (SUNIV_PIO_BASE + 0x00 + 0x00)
#define PIO_PA_DAT              (SUNIV_PIO_BASE + 0x00 + 0x10)

#define PIO_PD_CFG0             (SUNIV_PIO_BASE + 0x6C + 0x00)
#define PIO_PD_CFG1             (SUNIV_PIO_BASE + 0x6C + 0x04)
#define PIO_PD_CFG2             (SUNIV_PIO_BASE + 0x6C + 0x08)
#define PIO_PD_DAT              (SUNIV_PIO_BASE + 0x6C + 0x10)
#define PIO_PD_DRV0             (SUNIV_PIO_BASE + 0x6C + 0x14) /* +0x80: PD0..PD15 */
#define PIO_PD_DRV1             (SUNIV_PIO_BASE + 0x6C + 0x18) /* +0x84: PD16..PD21 */

#define PIO_PE_CFG0             (SUNIV_PIO_BASE + 0x90 + 0x00)
#define PIO_PE_CFG1             (SUNIV_PIO_BASE + 0x90 + 0x04)
#define PIO_PE_DAT              (SUNIV_PIO_BASE + 0x90 + 0x10)

/* DEBE (Display Engine Back-End, 0x01E60000) */
#define DEBE_MODCTL             (SUNIV_DEBE_BASE + 0x800)
#define DEBE_BACKCOLOR          (SUNIV_DEBE_BASE + 0x804)
#define DEBE_DISSIZE            (SUNIV_DEBE_BASE + 0x808)
#define DEBE_LAYSIZE(l)         (SUNIV_DEBE_BASE + 0x810 + 4U * (l))
#define DEBE_LAYCOOR(l)         (SUNIV_DEBE_BASE + 0x820 + 4U * (l))
#define DEBE_LAYLINEWIDTH(l)    (SUNIV_DEBE_BASE + 0x840 + 4U * (l))
#define DEBE_LAYFB_L32ADD(l)    (SUNIV_DEBE_BASE + 0x850 + 4U * (l))
#define DEBE_LAYFB_H4ADD        (SUNIV_DEBE_BASE + 0x860)
#define DEBE_REGBUFFCTL         (SUNIV_DEBE_BASE + 0x870)
#define DEBE_ATTCTL0(l)         (SUNIV_DEBE_BASE + 0x890 + 4U * (l))
#define DEBE_ATTCTL1(l)         (SUNIV_DEBE_BASE + 0x8A0 + 4U * (l))
#define DEBE_HWCCTL             (SUNIV_DEBE_BASE + 0x8D8)
#define DEBE_HWCFBCTL           (SUNIV_DEBE_BASE + 0x8E0)
#define DEBE_LAY_PALETTE(i)     (SUNIV_DEBE_BASE + 0x1000 + 4U * (i))
#define DEBE_HWC_PATTERN(i)     (SUNIV_DEBE_BASE + 0x1400 + 4U * (i))
#define DEBE_HWC_PALETTE(i)     (SUNIV_DEBE_BASE + 0x1600 + 4U * (i))

#define DEBE_MODCTL_HWC_EN          BIT(16)
#define DEBE_ATT0_WORKMOD_PALETTE   (1UL << 22)
#define DEBE_ATT0_WORKMOD_MASK      (3UL << 22)

/* DEFE (Display Engine Front-End, 0x01E00000) */
#define DEFE_EN_REG             (SUNIV_DEFE_BASE + 0x000)
#define DEFE_FRM_CTRL_REG       (SUNIV_DEFE_BASE + 0x004)
#define DEFE_BYPASS_REG         (SUNIV_DEFE_BASE + 0x008)
#define DEFE_BUF_ADDR0_REG      (SUNIV_DEFE_BASE + 0x020)
#define DEFE_BUF_ADDR1_REG      (SUNIV_DEFE_BASE + 0x024)
#define DEFE_BUF_ADDR2_REG      (SUNIV_DEFE_BASE + 0x028)
#define DEFE_TB_OFF0_REG        (SUNIV_DEFE_BASE + 0x030)
#define DEFE_TB_OFF1_REG        (SUNIV_DEFE_BASE + 0x034)
#define DEFE_TB_OFF2_REG        (SUNIV_DEFE_BASE + 0x038)
#define DEFE_LINESTRD0_REG      (SUNIV_DEFE_BASE + 0x040)
#define DEFE_LINESTRD1_REG      (SUNIV_DEFE_BASE + 0x044)
#define DEFE_LINESTRD2_REG      (SUNIV_DEFE_BASE + 0x048)
#define DEFE_INPUT_FMT_REG      (SUNIV_DEFE_BASE + 0x04C)
#define DEFE_OUTPUT_FMT_REG     (SUNIV_DEFE_BASE + 0x05C)
#define DEFE_STATUS_REG         (SUNIV_DEFE_BASE + 0x068)
#define DEFE_CSC_COEF_REG(c)    (SUNIV_DEFE_BASE + 0x070 + 4U * (c))
#define DEFE_CH0_INSIZE_REG     (SUNIV_DEFE_BASE + 0x100)
#define DEFE_CH0_OUTSIZE_REG    (SUNIV_DEFE_BASE + 0x104)
#define DEFE_CH0_HORZFACT_REG   (SUNIV_DEFE_BASE + 0x108)
#define DEFE_CH0_VERTFACT_REG   (SUNIV_DEFE_BASE + 0x10C)
#define DEFE_CH0_HORZPHASE_REG  (SUNIV_DEFE_BASE + 0x110)
#define DEFE_CH0_VERTPHASE0_REG (SUNIV_DEFE_BASE + 0x114)
#define DEFE_CH0_VERTPHASE1_REG (SUNIV_DEFE_BASE + 0x118)
#define DEFE_CH1_INSIZE_REG     (SUNIV_DEFE_BASE + 0x200)
#define DEFE_CH1_OUTSIZE_REG    (SUNIV_DEFE_BASE + 0x204)
#define DEFE_CH1_HORZFACT_REG   (SUNIV_DEFE_BASE + 0x208)
#define DEFE_CH1_VERTFACT_REG   (SUNIV_DEFE_BASE + 0x20C)
#define DEFE_CH1_HORZPHASE_REG  (SUNIV_DEFE_BASE + 0x210)
#define DEFE_CH1_VERTPHASE0_REG (SUNIV_DEFE_BASE + 0x214)
#define DEFE_CH1_VERTPHASE1_REG (SUNIV_DEFE_BASE + 0x218)
#define DEFE_CH0_HORZCOEF0(i)   (SUNIV_DEFE_BASE + 0x400 + 4U * (i))
#define DEFE_CH0_HORZCOEF1(i)   (SUNIV_DEFE_BASE + 0x480 + 4U * (i))
#define DEFE_CH0_VERTCOEF(i)    (SUNIV_DEFE_BASE + 0x500 + 4U * (i))
#define DEFE_CH1_HORZCOEF0(i)   (SUNIV_DEFE_BASE + 0x600 + 4U * (i))
#define DEFE_CH1_HORZCOEF1(i)   (SUNIV_DEFE_BASE + 0x680 + 4U * (i))
#define DEFE_CH1_VERTCOEF(i)    (SUNIV_DEFE_BASE + 0x700 + 4U * (i))

/* TCON0 (0x01C0C000) */
#define TCON_GCTL               (SUNIV_TCON_BASE + 0x00)
#define TCON_GINT0              (SUNIV_TCON_BASE + 0x04)
#define TCON_FRM_CTL            (SUNIV_TCON_BASE + 0x10)
#define TCON0_FRM_SEED_PR       (SUNIV_TCON_BASE + 0x14)
#define TCON0_FRM_SEED_PG       (SUNIV_TCON_BASE + 0x18)
#define TCON0_FRM_SEED_PB       (SUNIV_TCON_BASE + 0x1C)
#define TCON0_FRM_SEED_LR       (SUNIV_TCON_BASE + 0x20)
#define TCON0_FRM_SEED_LG       (SUNIV_TCON_BASE + 0x24)
#define TCON0_FRM_SEED_LB       (SUNIV_TCON_BASE + 0x28)
#define TCON0_FRM_TBL0          (SUNIV_TCON_BASE + 0x2C)
#define TCON0_FRM_TBL1          (SUNIV_TCON_BASE + 0x30)
#define TCON0_FRM_TBL2          (SUNIV_TCON_BASE + 0x34)
#define TCON0_FRM_TBL3          (SUNIV_TCON_BASE + 0x38)
#define TCON0_CTL               (SUNIV_TCON_BASE + 0x40)
#define TCON0_DCLK              (SUNIV_TCON_BASE + 0x44)
#define TCON0_BASIC0            (SUNIV_TCON_BASE + 0x48)
#define TCON0_BASIC1            (SUNIV_TCON_BASE + 0x4C)
#define TCON0_BASIC2            (SUNIV_TCON_BASE + 0x50)
#define TCON0_BASIC3            (SUNIV_TCON_BASE + 0x54)
#define TCON0_HV_IF             (SUNIV_TCON_BASE + 0x58)
#define TCON0_IO_POL            (SUNIV_TCON_BASE + 0x88)
#define TCON0_IO_TRI            (SUNIV_TCON_BASE + 0x8C)

/* Compact bytecode for ST7701 9-bit SPI init */
#define OP_BEGIN_WRITE  0x100U
#define OP_END_WRITE    0x101U
#define OP_CMD          0x102U
#define OP_DATA         0x103U
#define OP_DELAY        0x104U
#define OP_END          0x1FFU

static const uint16_t s_seq_laowu_hsd[] = {
    OP_BEGIN_WRITE,
    OP_CMD, 0xFF, OP_DATA, 0x77, OP_DATA, 0x01, OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x13,
    OP_CMD, 0xEF, OP_DATA, 0x08,
    OP_CMD, 0xFF, OP_DATA, 0x77, OP_DATA, 0x01, OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x10,
    OP_CMD, 0xC0, OP_DATA, 0x4F, OP_DATA, 0x00,
    OP_CMD, 0xC1, OP_DATA, 0x07, OP_DATA, 0x02,
    OP_CMD, 0xC2, OP_DATA, 0x31, OP_DATA, 0x05,
    OP_CMD, 0xC7, OP_DATA, 0x04,
    OP_CMD, 0xC3, OP_DATA, 0x82, OP_DATA, 0x18, OP_DATA, 0x0E,
    OP_CMD, 0xCC, OP_DATA, 0x10,
    OP_CMD, 0xB0,
        OP_DATA, 0x0A, OP_DATA, 0x14, OP_DATA, 0x1B, OP_DATA, 0x0D,
        OP_DATA, 0x10, OP_DATA, 0x05, OP_DATA, 0x07, OP_DATA, 0x08,
        OP_DATA, 0x06, OP_DATA, 0x22, OP_DATA, 0x03, OP_DATA, 0x11,
        OP_DATA, 0x10, OP_DATA, 0xAD, OP_DATA, 0x31, OP_DATA, 0x1B,
    OP_CMD, 0xB1,
        OP_DATA, 0x0A, OP_DATA, 0x14, OP_DATA, 0x1B, OP_DATA, 0x0D,
        OP_DATA, 0x10, OP_DATA, 0x05, OP_DATA, 0x07, OP_DATA, 0x08,
        OP_DATA, 0x06, OP_DATA, 0x22, OP_DATA, 0x03, OP_DATA, 0x11,
        OP_DATA, 0x10, OP_DATA, 0xAD, OP_DATA, 0x31, OP_DATA, 0x1B,
    OP_CMD, 0xFF, OP_DATA, 0x77, OP_DATA, 0x01, OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x11,
    OP_CMD, 0xB0, OP_DATA, 0x53,
    OP_CMD, 0xB1, OP_DATA, 0x60,
    OP_CMD, 0xB2, OP_DATA, 0x07,
    OP_CMD, 0xB3, OP_DATA, 0x80,
    OP_CMD, 0xB5, OP_DATA, 0x49,
    OP_CMD, 0xB7, OP_DATA, 0x85,
    OP_CMD, 0xB8, OP_DATA, 0x21,
    OP_CMD, 0xC1, OP_DATA, 0x78,
    OP_CMD, 0xC2, OP_DATA, 0x78,
    OP_CMD, 0xE0, OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x02,
    OP_CMD, 0xE1,
        OP_DATA, 0x03, OP_DATA, 0xA0, OP_DATA, 0x00, OP_DATA, 0x00,
        OP_DATA, 0x02, OP_DATA, 0xA0, OP_DATA, 0x00, OP_DATA, 0x00,
        OP_DATA, 0x00, OP_DATA, 0x33, OP_DATA, 0x33,
    OP_CMD, 0xE2,
        OP_DATA, 0x22, OP_DATA, 0x22, OP_DATA, 0x33, OP_DATA, 0x33,
        OP_DATA, 0x88, OP_DATA, 0xA0, OP_DATA, 0x00, OP_DATA, 0x00,
        OP_DATA, 0x87, OP_DATA, 0xA0, OP_DATA, 0x00, OP_DATA, 0x00,
    OP_CMD, 0xE3, OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x22, OP_DATA, 0x22,
    OP_CMD, 0xE4, OP_DATA, 0x44, OP_DATA, 0x44,
    OP_CMD, 0xE5,
        OP_DATA, 0x04, OP_DATA, 0x84, OP_DATA, 0xA0, OP_DATA, 0xA0,
        OP_DATA, 0x06, OP_DATA, 0x86, OP_DATA, 0xA0, OP_DATA, 0xA0,
        OP_DATA, 0x08, OP_DATA, 0x88, OP_DATA, 0xA0, OP_DATA, 0xA0,
        OP_DATA, 0x0A, OP_DATA, 0x8A, OP_DATA, 0xA0, OP_DATA, 0xA0,
    OP_CMD, 0xE6, OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x22, OP_DATA, 0x22,
    OP_CMD, 0xE7, OP_DATA, 0x44, OP_DATA, 0x44,
    OP_CMD, 0xE8,
        OP_DATA, 0x03, OP_DATA, 0x83, OP_DATA, 0xA0, OP_DATA, 0xA0,
        OP_DATA, 0x05, OP_DATA, 0x85, OP_DATA, 0xA0, OP_DATA, 0xA0,
        OP_DATA, 0x07, OP_DATA, 0x87, OP_DATA, 0xA0, OP_DATA, 0xA0,
        OP_DATA, 0x09, OP_DATA, 0x89, OP_DATA, 0xA0, OP_DATA, 0xA0,
    OP_CMD, 0xEB,
        OP_DATA, 0x00, OP_DATA, 0x01, OP_DATA, 0xE4, OP_DATA, 0xE4,
        OP_DATA, 0x88, OP_DATA, 0x00, OP_DATA, 0x40,
    OP_CMD, 0xEC, OP_DATA, 0x3C, OP_DATA, 0x01,
    OP_CMD, 0xED,
        OP_DATA, 0xAB, OP_DATA, 0x89, OP_DATA, 0x76, OP_DATA, 0x54,
        OP_DATA, 0x02, OP_DATA, 0xFF, OP_DATA, 0xFF, OP_DATA, 0xFF,
        OP_DATA, 0xFF, OP_DATA, 0xFF, OP_DATA, 0xFF, OP_DATA, 0x20,
        OP_DATA, 0x45, OP_DATA, 0x67, OP_DATA, 0x98, OP_DATA, 0xBA,
    OP_CMD, 0x36, OP_DATA, 0x10,
    OP_CMD, 0xFF, OP_DATA, 0x77, OP_DATA, 0x01, OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x13,
    OP_CMD, 0xE8, OP_DATA, 0x00, OP_DATA, 0x0E,
    OP_CMD, 0x20,
    OP_CMD, 0x3A, OP_DATA, 0x50,
    OP_CMD, 0x11,
    OP_END_WRITE,
    OP_DELAY, 150,
    OP_BEGIN_WRITE,
    OP_CMD, 0xE8, OP_DATA, 0x00, OP_DATA, 0x0C,
    OP_END_WRITE,
    OP_DELAY, 100,
    OP_BEGIN_WRITE,
    OP_CMD, 0xE8, OP_DATA, 0x00, OP_DATA, 0x00,
    OP_CMD, 0xFF, OP_DATA, 0x77, OP_DATA, 0x01, OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x00,
    OP_CMD, 0x29,
    OP_END_WRITE,
    OP_DELAY, 20,
    OP_END,
};

static const uint16_t s_seq_boe[] = {
    OP_BEGIN_WRITE,
    OP_CMD, 0xFF, OP_DATA, 0x77, OP_DATA, 0x01, OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x13,
    OP_CMD, 0xEF, OP_DATA, 0x08,
    OP_CMD, 0xFF, OP_DATA, 0x77, OP_DATA, 0x01, OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x10,
    OP_CMD, 0xC0, OP_DATA, 0x4F, OP_DATA, 0x00,
    OP_CMD, 0xC1, OP_DATA, 0x10, OP_DATA, 0x0C,
    OP_CMD, 0xC2, OP_DATA, 0x07, OP_DATA, 0x0A,
    OP_CMD, 0xC3, OP_DATA, 0x82, OP_DATA, 0x18, OP_DATA, 0x0E,
    OP_CMD, 0xCC, OP_DATA, 0x10,
    OP_CMD, 0xB0,
        OP_DATA, 0x00, OP_DATA, 0x15, OP_DATA, 0x1D, OP_DATA, 0x0C,
        OP_DATA, 0x10, OP_DATA, 0x05, OP_DATA, 0x0C, OP_DATA, 0x07,
        OP_DATA, 0x05, OP_DATA, 0x29, OP_DATA, 0x03, OP_DATA, 0x11,
        OP_DATA, 0x0F, OP_DATA, 0x30, OP_DATA, 0x36, OP_DATA, 0x1F,
    OP_CMD, 0xB1,
        OP_DATA, 0x00, OP_DATA, 0x12, OP_DATA, 0x18, OP_DATA, 0x0C,
        OP_DATA, 0x10, OP_DATA, 0x06, OP_DATA, 0x02, OP_DATA, 0x09,
        OP_DATA, 0x0A, OP_DATA, 0x1E, OP_DATA, 0x06, OP_DATA, 0x12,
        OP_DATA, 0x10, OP_DATA, 0x26, OP_DATA, 0x2E, OP_DATA, 0x1F,
    OP_CMD, 0xFF, OP_DATA, 0x77, OP_DATA, 0x01, OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x11,
    OP_CMD, 0xB0, OP_DATA, 0x45,
    OP_CMD, 0xB1, OP_DATA, 0x60,
    OP_CMD, 0xB2, OP_DATA, 0x81,
    OP_CMD, 0xB3, OP_DATA, 0x80,
    OP_CMD, 0xB5, OP_DATA, 0x4E,
    OP_CMD, 0xB7, OP_DATA, 0x85,
    OP_CMD, 0xB8, OP_DATA, 0x33,
    OP_CMD, 0xC0, OP_DATA, 0x89,
    OP_CMD, 0xB9, OP_DATA, 0x10,
    OP_CMD, 0xC1, OP_DATA, 0x78,
    OP_CMD, 0xC2, OP_DATA, 0x78,
    OP_CMD, 0xD0, OP_DATA, 0x88,
    OP_CMD, 0xE0, OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x02,
    OP_CMD, 0xE1,
        OP_DATA, 0x05, OP_DATA, 0x28, OP_DATA, 0x00, OP_DATA, 0x28,
        OP_DATA, 0x06, OP_DATA, 0x28, OP_DATA, 0x00, OP_DATA, 0x28,
        OP_DATA, 0x0E, OP_DATA, 0x40, OP_DATA, 0x40,
    OP_CMD, 0xE2,
        OP_DATA, 0x20, OP_DATA, 0x20, OP_DATA, 0x40, OP_DATA, 0x40,
        OP_DATA, 0x97, OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x00,
        OP_DATA, 0x97, OP_DATA, 0x8C, OP_DATA, 0x00, OP_DATA, 0x8C,
        OP_DATA, 0x00,
    OP_CMD, 0xE3, OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x22, OP_DATA, 0x22,
    OP_CMD, 0xE4, OP_DATA, 0x44, OP_DATA, 0x44,
    OP_CMD, 0xE5,
        OP_DATA, 0x0D, OP_DATA, 0x93, OP_DATA, 0x2C, OP_DATA, 0x8C,
        OP_DATA, 0x0F, OP_DATA, 0x95, OP_DATA, 0x2C, OP_DATA, 0x8C,
        OP_DATA, 0x09, OP_DATA, 0x8F, OP_DATA, 0x2C, OP_DATA, 0x8C,
        OP_DATA, 0x0B, OP_DATA, 0x91, OP_DATA, 0x2C, OP_DATA, 0x8C,
    OP_CMD, 0xE6, OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x22, OP_DATA, 0x22,
    OP_CMD, 0xE7, OP_DATA, 0x44, OP_DATA, 0x44,
    OP_CMD, 0xE8,
        OP_DATA, 0x0C, OP_DATA, 0x92, OP_DATA, 0x2C, OP_DATA, 0x8C,
        OP_DATA, 0x0E, OP_DATA, 0x94, OP_DATA, 0x2C, OP_DATA, 0x8C,
        OP_DATA, 0x08, OP_DATA, 0x8E, OP_DATA, 0x2C, OP_DATA, 0x8C,
        OP_DATA, 0x0A, OP_DATA, 0x90, OP_DATA, 0x2C, OP_DATA, 0x8C,
    OP_CMD, 0xEB,
        OP_DATA, 0x00, OP_DATA, 0x01, OP_DATA, 0x4E, OP_DATA, 0x4E,
        OP_DATA, 0x44, OP_DATA, 0x88, OP_DATA, 0x40,
    OP_CMD, 0xEC, OP_DATA, 0x7D, OP_DATA, 0x00,
    OP_CMD, 0xED,
        OP_DATA, 0x77, OP_DATA, 0x66, OP_DATA, 0x55, OP_DATA, 0x44,
        OP_DATA, 0xA8, OP_DATA, 0x9F, OP_DATA, 0x02, OP_DATA, 0xFF,
        OP_DATA, 0xFF, OP_DATA, 0x20, OP_DATA, 0xF9, OP_DATA, 0x8A,
        OP_DATA, 0x44, OP_DATA, 0x55, OP_DATA, 0x66, OP_DATA, 0x77,
    OP_CMD, 0xEF, OP_DATA, 0x08, OP_DATA, 0x08, OP_DATA, 0x08, OP_DATA, 0x45, OP_DATA, 0x3F, OP_DATA, 0x54,
    OP_CMD, 0xFF, OP_DATA, 0x77, OP_DATA, 0x01, OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x13,
    OP_CMD, 0xE8, OP_DATA, 0x00, OP_DATA, 0x0E,
    OP_CMD, 0x3A, OP_DATA, 0x50,
    OP_CMD, 0xFF, OP_DATA, 0x77, OP_DATA, 0x01, OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x00,
    OP_CMD, 0x11,
    OP_END_WRITE,
    OP_DELAY, 120,
    OP_BEGIN_WRITE,
    OP_CMD, 0xFF, OP_DATA, 0x77, OP_DATA, 0x01, OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x13,
    OP_CMD, 0xE8, OP_DATA, 0x00, OP_DATA, 0x0C,
    OP_END_WRITE,
    OP_DELAY, 10,
    OP_BEGIN_WRITE,
    OP_CMD, 0xE8, OP_DATA, 0x00, OP_DATA, 0x00,
    OP_CMD, 0xFF, OP_DATA, 0x77, OP_DATA, 0x01, OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x00,
    OP_CMD, 0x29,
    OP_END_WRITE,
    OP_DELAY, 20,
    OP_BEGIN_WRITE,
    OP_CMD, 0x35, OP_DATA, 0x00,
    OP_END_WRITE,
    OP_END,
};

/* BOE 0.35" 720x1280 panel init sequence (from upstream boe_035.dts) */
static const uint16_t s_seq_boe_035[] = {
    OP_BEGIN_WRITE,
    OP_CMD, 0xB9, OP_DATA, 0xF1, OP_DATA, 0x12, OP_DATA, 0x83,
    OP_CMD, 0xB1, OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0xDA, OP_DATA, 0x80,
    OP_CMD, 0xB2, OP_DATA, 0xC8, OP_DATA, 0x12, OP_DATA, 0xF0,
    OP_CMD, 0xB3, OP_DATA, 0x10, OP_DATA, 0x10, OP_DATA, 0x28, OP_DATA, 0x28,
                  OP_DATA, 0x03, OP_DATA, 0xFF, OP_DATA, 0x00, OP_DATA, 0x00,
                  OP_DATA, 0x00, OP_DATA, 0x00,
    OP_CMD, 0xB4, OP_DATA, 0x80,
    OP_CMD, 0xB5, OP_DATA, 0x0A, OP_DATA, 0x0A,
    OP_CMD, 0xB6, OP_DATA, 0x4B, OP_DATA, 0x4B,
    OP_CMD, 0xB8, OP_DATA, 0x26, OP_DATA, 0x22, OP_DATA, 0xF0, OP_DATA, 0x63,
    OP_CMD, 0xBA, OP_DATA, 0x32, OP_DATA, 0x81, OP_DATA, 0x05, OP_DATA, 0xF9,
                  OP_DATA, 0x0E, OP_DATA, 0x0E, OP_DATA, 0x20, OP_DATA, 0x00,
                  OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x00,
                  OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x44, OP_DATA, 0x25,
                  OP_DATA, 0x00, OP_DATA, 0x90, OP_DATA, 0x0A, OP_DATA, 0x00,
                  OP_DATA, 0x00, OP_DATA, 0x01, OP_DATA, 0x4F, OP_DATA, 0x01,
                  OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x37,
    OP_CMD, 0xBC, OP_DATA, 0x47,
    OP_CMD, 0xBF, OP_DATA, 0x02, OP_DATA, 0x11, OP_DATA, 0x00,
    OP_CMD, 0xC0, OP_DATA, 0x73, OP_DATA, 0x73, OP_DATA, 0x50, OP_DATA, 0x50,
                  OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x12, OP_DATA, 0x70, OP_DATA, 0x00,
    OP_CMD, 0xC1, OP_DATA, 0x53, OP_DATA, 0x00, OP_DATA, 0x32, OP_DATA, 0x32,
                  OP_DATA, 0x77, OP_DATA, 0xF4, OP_DATA, 0xFF, OP_DATA, 0xFF,
                  OP_DATA, 0xCC, OP_DATA, 0xCC, OP_DATA, 0x77, OP_DATA, 0x77,
    OP_CMD, 0xC6, OP_DATA, 0x82, OP_DATA, 0x00, OP_DATA, 0xBF, OP_DATA, 0xFF, OP_DATA, 0x00, OP_DATA, 0xFF,
    OP_CMD, 0xC7, OP_DATA, 0xB8, OP_DATA, 0x00, OP_DATA, 0x0A, OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x00,
    OP_CMD, 0xC8, OP_DATA, 0x10, OP_DATA, 0x40, OP_DATA, 0x1E, OP_DATA, 0x02,
    OP_CMD, 0xCC, OP_DATA, 0x0B,
    OP_CMD, 0xE0, OP_DATA, 0x00, OP_DATA, 0x0B, OP_DATA, 0x12, OP_DATA, 0x25,
                  OP_DATA, 0x30, OP_DATA, 0x39, OP_DATA, 0x42, OP_DATA, 0x37,
                  OP_DATA, 0x07, OP_DATA, 0x0D, OP_DATA, 0x0D, OP_DATA, 0x11,
                  OP_DATA, 0x13, OP_DATA, 0x10, OP_DATA, 0x12, OP_DATA, 0x12,
                  OP_DATA, 0x19, OP_DATA, 0x00, OP_DATA, 0x0B, OP_DATA, 0x12,
                  OP_DATA, 0x25, OP_DATA, 0x30, OP_DATA, 0x39, OP_DATA, 0x42,
                  OP_DATA, 0x37, OP_DATA, 0x07, OP_DATA, 0x0D, OP_DATA, 0x0D,
                  OP_DATA, 0x11, OP_DATA, 0x13, OP_DATA, 0x10, OP_DATA, 0x12,
                  OP_DATA, 0x12, OP_DATA, 0x19,
    OP_CMD, 0xE3, OP_DATA, 0x07, OP_DATA, 0x07, OP_DATA, 0x0B, OP_DATA, 0x0B,
                  OP_DATA, 0x0B, OP_DATA, 0x0B, OP_DATA, 0x00, OP_DATA, 0x00,
                  OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0xFF, OP_DATA, 0x00,
                  OP_DATA, 0xC0, OP_DATA, 0x10,
    OP_CMD, 0xE9, OP_DATA, 0xC8, OP_DATA, 0x10, OP_DATA, 0x10, OP_DATA, 0x05,
                  OP_DATA, 0x0F, OP_DATA, 0x80, OP_DATA, 0x81, OP_DATA, 0x12,
                  OP_DATA, 0x31, OP_DATA, 0x23, OP_DATA, 0xAF, OP_DATA, 0x8D,
                  OP_DATA, 0x80, OP_DATA, 0x81, OP_DATA, 0x7F, OP_DATA, 0x10,
                  OP_DATA, 0x03, OP_DATA, 0x00, OP_DATA, 0x19, OP_DATA, 0x00,
                  OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x03, OP_DATA, 0x00,
                  OP_DATA, 0x19, OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x00,
                  OP_DATA, 0x4F, OP_DATA, 0x8A, OP_DATA, 0xCA, OP_DATA, 0xB7,
                  OP_DATA, 0x58, OP_DATA, 0x31, OP_DATA, 0x75, OP_DATA, 0x31,
                  OP_DATA, 0x31, OP_DATA, 0x88, OP_DATA, 0x88, OP_DATA, 0x4F,
                  OP_DATA, 0x89, OP_DATA, 0xBA, OP_DATA, 0xB6, OP_DATA, 0x48,
                  OP_DATA, 0x20, OP_DATA, 0x64, OP_DATA, 0x20, OP_DATA, 0x20,
                  OP_DATA, 0x88, OP_DATA, 0x88, OP_DATA, 0x00, OP_DATA, 0x00,
                  OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x80,
                  OP_DATA, 0x81, OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x00,
                  OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x00,
    OP_CMD, 0xEA, OP_DATA, 0x96, OP_DATA, 0x1F, OP_DATA, 0x01, OP_DATA, 0x01,
                  OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x03, OP_DATA, 0x1C,
                  OP_DATA, 0x43, OP_DATA, 0x03, OP_DATA, 0x03, OP_DATA, 0x00,
                  OP_DATA, 0x48, OP_DATA, 0xF2, OP_DATA, 0x0A, OP_DATA, 0xB0,
                  OP_DATA, 0x28, OP_DATA, 0x46, OP_DATA, 0x02, OP_DATA, 0x46,
                  OP_DATA, 0x9B, OP_DATA, 0x88, OP_DATA, 0x88, OP_DATA, 0x48,
                  OP_DATA, 0xF3, OP_DATA, 0x1A, OP_DATA, 0xB1, OP_DATA, 0x38,
                  OP_DATA, 0x57, OP_DATA, 0x13, OP_DATA, 0x57, OP_DATA, 0xAC,
                  OP_DATA, 0x88, OP_DATA, 0x88, OP_DATA, 0x23, OP_DATA, 0x10,
                  OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x74, OP_DATA, 0x00,
                  OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x00, OP_DATA, 0x00,
                  OP_DATA, 0x00, OP_DATA, 0x0D, OP_DATA, 0x80, OP_DATA, 0x00,
                  OP_DATA, 0xF0, OP_DATA, 0x00, OP_DATA, 0x05, OP_DATA, 0x04,
                  OP_DATA, 0x12, OP_DATA, 0x30, OP_DATA, 0x70, OP_DATA, 0x80,
                  OP_DATA, 0x81, OP_DATA, 0x70, OP_DATA, 0x80, OP_DATA, 0x81, OP_DATA, 0x00,
    OP_CMD, 0xEF, OP_DATA, 0xFF, OP_DATA, 0xFF, OP_DATA, 0x01,
    OP_CMD, 0x11,
    OP_END_WRITE,
    OP_DELAY, 120,
    OP_BEGIN_WRITE,
    OP_CMD, 0x29,
    OP_END_WRITE,
    OP_DELAY, 20,
    OP_END,
};

/* HSD NV3052 720x1280 panel init sequence (from upstream hsd_nv3052.dts) */
static const uint16_t s_seq_hsd_nv3052[] = {
    OP_BEGIN_WRITE,
    OP_CMD, 0xFF, OP_DATA, 0x30, OP_CMD, 0xFF, OP_DATA, 0x52, OP_CMD, 0xFF, OP_DATA, 0x01,
    OP_CMD, 0xE3, OP_DATA, 0x00, OP_CMD, 0xF6, OP_DATA, 0xC0, OP_CMD, 0xF0, OP_DATA, 0x00,
    OP_CMD, 0x0A, OP_DATA, 0x00, OP_CMD, 0x23, OP_DATA, 0x92, OP_CMD, 0x24, OP_DATA, 0x10,
    OP_CMD, 0x25, OP_DATA, 0x0A, OP_CMD, 0x26, OP_DATA, 0x2E, OP_CMD, 0x27, OP_DATA, 0x2E,
    OP_CMD, 0x29, OP_DATA, 0x04, OP_CMD, 0x2A, OP_DATA, 0xFF, OP_CMD, 0x38, OP_DATA, 0x9C,
    OP_CMD, 0x39, OP_DATA, 0xA7, OP_CMD, 0x3A, OP_DATA, 0x5E, OP_CMD, 0x49, OP_DATA, 0x3C,
    OP_CMD, 0x91, OP_DATA, 0x67, OP_CMD, 0x92, OP_DATA, 0x67, OP_CMD, 0xA0, OP_DATA, 0x55,
    OP_CMD, 0xA1, OP_DATA, 0x50, OP_CMD, 0xA4, OP_DATA, 0x9C, OP_CMD, 0xA7, OP_DATA, 0x02,
    OP_CMD, 0xA8, OP_DATA, 0x01, OP_CMD, 0xA9, OP_DATA, 0x01, OP_CMD, 0xAA, OP_DATA, 0xFC,
    OP_CMD, 0xAB, OP_DATA, 0x28, OP_CMD, 0xAC, OP_DATA, 0x06, OP_CMD, 0xAD, OP_DATA, 0x06,
    OP_CMD, 0xAE, OP_DATA, 0x06, OP_CMD, 0xAF, OP_DATA, 0x03, OP_CMD, 0xB0, OP_DATA, 0x08,
    OP_CMD, 0xB1, OP_DATA, 0x26, OP_CMD, 0xB2, OP_DATA, 0x28, OP_CMD, 0xB3, OP_DATA, 0x28,
    OP_CMD, 0xB4, OP_DATA, 0x03, OP_CMD, 0xB5, OP_DATA, 0x08, OP_CMD, 0xB6, OP_DATA, 0x26,
    OP_CMD, 0xB7, OP_DATA, 0x08, OP_CMD, 0xB8, OP_DATA, 0x26,
    OP_CMD, 0xFF, OP_DATA, 0x30, OP_CMD, 0xFF, OP_DATA, 0x52, OP_CMD, 0xFF, OP_DATA, 0x02,
    OP_CMD, 0xB1, OP_DATA, 0x11, OP_CMD, 0xD1, OP_DATA, 0x15, OP_CMD, 0xB4, OP_DATA, 0x2F,
    OP_CMD, 0xD4, OP_DATA, 0x31, OP_CMD, 0xB2, OP_DATA, 0x13, OP_CMD, 0xD2, OP_DATA, 0x15,
    OP_CMD, 0xB3, OP_DATA, 0x2D, OP_CMD, 0xD3, OP_DATA, 0x33, OP_CMD, 0xB6, OP_DATA, 0x22,
    OP_CMD, 0xD6, OP_DATA, 0x24, OP_CMD, 0xB7, OP_DATA, 0x3D, OP_CMD, 0xD7, OP_DATA, 0x41,
    OP_CMD, 0xC1, OP_DATA, 0x08, OP_CMD, 0xE1, OP_DATA, 0x08, OP_CMD, 0xB8, OP_DATA, 0x0D,
    OP_CMD, 0xD8, OP_DATA, 0x0D, OP_CMD, 0xB9, OP_DATA, 0x04, OP_CMD, 0xD9, OP_DATA, 0x04,
    OP_CMD, 0xBD, OP_DATA, 0x15, OP_CMD, 0xDD, OP_DATA, 0x15, OP_CMD, 0xBC, OP_DATA, 0x13,
    OP_CMD, 0xDC, OP_DATA, 0x13, OP_CMD, 0xBB, OP_DATA, 0x11, OP_CMD, 0xDB, OP_DATA, 0x11,
    OP_CMD, 0xBA, OP_DATA, 0x11, OP_CMD, 0xDA, OP_DATA, 0x11, OP_CMD, 0xBE, OP_DATA, 0x17,
    OP_CMD, 0xDE, OP_DATA, 0x19, OP_CMD, 0xBF, OP_DATA, 0x0F, OP_CMD, 0xDF, OP_DATA, 0x11,
    OP_CMD, 0xC0, OP_DATA, 0x16, OP_CMD, 0xE0, OP_DATA, 0x18, OP_CMD, 0xB5, OP_DATA, 0x37,
    OP_CMD, 0xD5, OP_DATA, 0x34, OP_CMD, 0xB0, OP_DATA, 0x02, OP_CMD, 0xD0, OP_DATA, 0x05,
    OP_CMD, 0xFF, OP_DATA, 0x30, OP_CMD, 0xFF, OP_DATA, 0x52, OP_CMD, 0xFF, OP_DATA, 0x03,
    OP_CMD, 0x05, OP_DATA, 0x00, OP_CMD, 0x06, OP_DATA, 0x00, OP_CMD, 0x08, OP_DATA, 0x06,
    OP_CMD, 0x09, OP_DATA, 0x07, OP_CMD, 0x25, OP_DATA, 0x32, OP_CMD, 0x2A, OP_DATA, 0x0A,
    OP_CMD, 0x2B, OP_DATA, 0x0B, OP_CMD, 0x70, OP_DATA, 0x0F, OP_CMD, 0x71, OP_DATA, 0xC0,
    OP_CMD, 0x30, OP_DATA, 0x2A, OP_CMD, 0x31, OP_DATA, 0x2A, OP_CMD, 0x32, OP_DATA, 0x2A,
    OP_CMD, 0x33, OP_DATA, 0x2A, OP_CMD, 0x34, OP_DATA, 0xB1, OP_CMD, 0x35, OP_DATA, 0x76,
    OP_CMD, 0x36, OP_DATA, 0x08, OP_CMD, 0x40, OP_DATA, 0x07, OP_CMD, 0x41, OP_DATA, 0x08,
    OP_CMD, 0x42, OP_DATA, 0x09, OP_CMD, 0x43, OP_DATA, 0x0A, OP_CMD, 0x45, OP_DATA, 0x04,
    OP_CMD, 0x46, OP_DATA, 0x05, OP_CMD, 0x48, OP_DATA, 0x06, OP_CMD, 0x49, OP_DATA, 0x07,
    OP_CMD, 0x50, OP_DATA, 0x0B, OP_CMD, 0x51, OP_DATA, 0x0C, OP_CMD, 0x52, OP_DATA, 0x0D,
    OP_CMD, 0x53, OP_DATA, 0x0E, OP_CMD, 0x55, OP_DATA, 0x08, OP_CMD, 0x56, OP_DATA, 0x09,
    OP_CMD, 0x58, OP_DATA, 0x0A, OP_CMD, 0x59, OP_DATA, 0x0B, OP_CMD, 0x80, OP_DATA, 0x1F,
    OP_CMD, 0x81, OP_DATA, 0x00, OP_CMD, 0x82, OP_DATA, 0x16, OP_CMD, 0x83, OP_DATA, 0x15,
    OP_CMD, 0x84, OP_DATA, 0x0A, OP_CMD, 0x85, OP_DATA, 0x0C, OP_CMD, 0x86, OP_DATA, 0x0E,
    OP_CMD, 0x87, OP_DATA, 0x10, OP_CMD, 0x88, OP_DATA, 0x02, OP_CMD, 0x8F, OP_DATA, 0x06,
    OP_CMD, 0x96, OP_DATA, 0x1F, OP_CMD, 0x97, OP_DATA, 0x00, OP_CMD, 0x98, OP_DATA, 0x18,
    OP_CMD, 0x99, OP_DATA, 0x17, OP_CMD, 0x9A, OP_DATA, 0x09, OP_CMD, 0x9B, OP_DATA, 0x0B,
    OP_CMD, 0x9C, OP_DATA, 0x0D, OP_CMD, 0x9D, OP_DATA, 0x0F, OP_CMD, 0x9E, OP_DATA, 0x01,
    OP_CMD, 0xA5, OP_DATA, 0x05, OP_CMD, 0xB0, OP_DATA, 0x00, OP_CMD, 0xB1, OP_DATA, 0x1F,
    OP_CMD, 0xB2, OP_DATA, 0x16, OP_CMD, 0xB3, OP_DATA, 0x15, OP_CMD, 0xB4, OP_DATA, 0x0F,
    OP_CMD, 0xB5, OP_DATA, 0x0D, OP_CMD, 0xB6, OP_DATA, 0x0B, OP_CMD, 0xB7, OP_DATA, 0x09,
    OP_CMD, 0xB8, OP_DATA, 0x05, OP_CMD, 0xBF, OP_DATA, 0x01, OP_CMD, 0xC6, OP_DATA, 0x00,
    OP_CMD, 0xC7, OP_DATA, 0x1F, OP_CMD, 0xC8, OP_DATA, 0x18, OP_CMD, 0xC9, OP_DATA, 0x17,
    OP_CMD, 0xCA, OP_DATA, 0x10, OP_CMD, 0xCB, OP_DATA, 0x0E, OP_CMD, 0xCC, OP_DATA, 0x0C,
    OP_CMD, 0xCD, OP_DATA, 0x0A, OP_CMD, 0xCE, OP_DATA, 0x06, OP_CMD, 0xD5, OP_DATA, 0x02,
    OP_CMD, 0xFF, OP_DATA, 0x30, OP_CMD, 0xFF, OP_DATA, 0x52, OP_CMD, 0xFF, OP_DATA, 0x00,
    OP_CMD, 0x36, OP_DATA, 0x0A,
    OP_CMD, 0x11,
    OP_END_WRITE,
    OP_DELAY, 200,
    OP_BEGIN_WRITE,
    OP_CMD, 0x29,
    OP_END_WRITE,
    OP_DELAY, 100,
    OP_END,
};

static volatile uint32_t s_vsync_count = 0;
static SemaphoreHandle_t s_vsync_sem = NULL;
static StaticSemaphore_t s_vsync_sem_buf;
static uint32_t s_cs_pin = 11U; /* PE11 for v0.5/0.6, PE3 for v0.2/0.3 */
static uint32_t s_panel_w = DISP_PANEL_WIDTH;
static uint32_t s_panel_h = DISP_PANEL_HEIGHT;
static bool s_yflip = false;
static disp_layer_snapshot_t s_layers[4];
static uint32_t s_palette[256];

static struct {
    bool     enabled;
    int      percent;
    bool     charging;
    bool     show_percent;
    uint32_t color;
} s_hwc_state = { false, 100, false, true, 0xFFFFFFFFUL };

static void hwc_apply_hw(void);

static inline void spi_gpio_set_sda(int v)
{
    if (v) REG32(PIO_PE_DAT) |= BIT(4);
    else   REG32(PIO_PE_DAT) &= ~BIT(4);
}

static inline void spi_gpio_set_scl(int v)
{
    if (v) REG32(PIO_PD_DAT) |= BIT(19);
    else   REG32(PIO_PD_DAT) &= ~BIT(19);
}

static inline void spi_gpio_set_cs(int v)
{
    if (v) REG32(PIO_PE_DAT) |= BIT(s_cs_pin);
    else   REG32(PIO_PE_DAT) &= ~BIT(s_cs_pin);
}

static void st7701_write_9bit(int dc_bit, uint8_t val)
{
    spi_gpio_set_scl(0);
    spi_gpio_set_sda(dc_bit);
    bsp_udelay(1);
    spi_gpio_set_scl(1);
    bsp_udelay(1);

    for (int i = 0; i < 8; i++) {
        spi_gpio_set_scl(0);
        spi_gpio_set_sda((val & 0x80U) ? 1 : 0);
        val <<= 1;
        bsp_udelay(1);
        spi_gpio_set_scl(1);
        bsp_udelay(1);
    }
    spi_gpio_set_scl(0);
}

/* ---- HG4274 (G6 / GC9503-based 360x640 RGB565 SYNC, inverted mount) ---- */
static const uint8_t s_g6_gamma[52] = {
    0x00, 0x00, 0x00, 0x04, 0x00, 0x50, 0x00, 0x7F, 0x00, 0xB9, 0x00, 0xE4, 0x01, 0x19,
    0x01, 0x41, 0x01, 0x50, 0x01, 0x6E, 0x01, 0xAB, 0x02, 0x13, 0x02, 0x3A, 0x02, 0x54,
    0x02, 0x88, 0x02, 0xC1, 0x02, 0xE3, 0x03, 0x2A, 0x03, 0x46, 0x03, 0x5A, 0x03, 0x77,
    0x03, 0x99, 0x03, 0xBC, 0x03, 0xD7, 0x03, 0xFA, 0x03, 0xFF
};

static void g6_write_9bit(uint16_t word)
{
    spi_gpio_set_scl(0);
    spi_gpio_set_cs(0);
    bsp_udelay(5);
    for (int bit = 8; bit >= 0; --bit) {
        spi_gpio_set_scl(0);
        spi_gpio_set_sda((word >> bit) & 1);
        bsp_udelay(5); /* t_DS setup time */
        spi_gpio_set_scl(1);
        bsp_udelay(5); /* t_DH hold time after rising edge */
    }
    spi_gpio_set_scl(0);
    bsp_udelay(5);
    spi_gpio_set_cs(1);
    bsp_udelay(5);
}

static void g6_send_cmd(uint8_t cmd, const uint8_t *data, size_t len)
{
    g6_write_9bit((uint16_t)cmd);
    for (size_t i = 0; i < len; i++) {
        g6_write_9bit((uint16_t)(0x100U | data[i]));
    }
}

static void g6_run_init_seq(void)
{
    static const uint8_t d_f0[] = {0x55, 0xAA, 0x52, 0x08, 0x00};
    static const uint8_t d_f6[] = {0x5A, 0x87};
    static const uint8_t d_c1[] = {0x3F};
    static const uint8_t d_cd[] = {0x25};
    static const uint8_t d_c9[] = {0x10};
    static const uint8_t d_f8[] = {0x8A};
    static const uint8_t d_ac[] = {0x45};
    static const uint8_t d_a7[] = {0x47};
    static const uint8_t d_b0[] = {0x8B, 0x05, 0x12, 0x18, 0x18};
    static const uint8_t d_b1[] = {0x11};
    static const uint8_t d_3a[] = {0x50};
    static const uint8_t d_6d[] = {
        0x00, 0x1F, 0x19, 0x1A, 0x10, 0x0E, 0x0C, 0x0A, 0x02, 0x07,
        0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E,
        0x1E, 0x1E, 0x08, 0x01, 0x09, 0x0B, 0x0D, 0x0F, 0x1A, 0x19,
        0x1F, 0x00
    };
    static const uint8_t d_64[] = {
        0x30, 0x01, 0x02, 0x81, 0x03, 0x03, 0x30, 0x02,
        0x02, 0x82, 0x03, 0x03, 0x7A, 0x7A, 0x7A, 0x7A
    };
    static const uint8_t d_65[] = {
        0x30, 0x03, 0x02, 0x83, 0x03, 0x03, 0x30, 0x04,
        0x02, 0x84, 0x03, 0x03, 0x7A, 0x7A, 0x7A, 0x7A
    };
    static const uint8_t d_66[] = {
        0x30, 0x05, 0x02, 0x85, 0x03, 0x03, 0x30, 0x06,
        0x02, 0x86, 0x03, 0x03, 0x7A, 0x7A, 0x7A, 0x7A
    };
    static const uint8_t d_67[] = {
        0x30, 0x07, 0x02, 0x87, 0x03, 0x03, 0x30, 0x08,
        0x02, 0x88, 0x03, 0x03, 0x7A, 0x7A, 0x7A, 0x7A
    };
    static const uint8_t d_68[] = {
        0x00, 0x08, 0x15, 0x08, 0x15, 0x7A, 0x7A, 0x08,
        0x15, 0x08, 0x15, 0x7A, 0x7A
    };
    static const uint8_t d_60[] = {0x38, 0x02, 0x7A, 0x7A, 0x38, 0x03, 0x7A, 0x7A};
    static const uint8_t d_63[] = {0x32, 0x8A, 0x7A, 0x7A, 0x32, 0x8B, 0x7A, 0x7A};
    static const uint8_t d_69[] = {0x04, 0x22, 0x14, 0x22, 0x14, 0x22, 0x08};
    static const uint8_t d_6b[] = {0x07};
    static const uint8_t d_7a[] = {0x08, 0x13};
    static const uint8_t d_7b[] = {0x08, 0x13};

    spi_gpio_set_cs(1);
    spi_gpio_set_scl(0);
    spi_gpio_set_sda(0);
    bsp_mdelay(10);

    /* Ensure GC9503 exits active display state cleanly on hot re-init / BL->RTOS handoff */
    g6_send_cmd(0x28, NULL, 0);
    g6_send_cmd(0x10, NULL, 0);
    bsp_mdelay(120);

    g6_send_cmd(0xF0, d_f0, sizeof(d_f0));
    g6_send_cmd(0xF6, d_f6, sizeof(d_f6));
    g6_send_cmd(0xC1, d_c1, sizeof(d_c1));
    g6_send_cmd(0xCD, d_cd, sizeof(d_cd));
    g6_send_cmd(0xC9, d_c9, sizeof(d_c9));
    g6_send_cmd(0xF8, d_f8, sizeof(d_f8));
    g6_send_cmd(0xAC, d_ac, sizeof(d_ac));
    g6_send_cmd(0xA7, d_a7, sizeof(d_a7));
    g6_send_cmd(0xB0, d_b0, sizeof(d_b0));
    g6_send_cmd(0xB1, d_b1, sizeof(d_b1));
    g6_send_cmd(0x3A, d_3a, sizeof(d_3a));
    g6_send_cmd(0x6D, d_6d, sizeof(d_6d));
    g6_send_cmd(0x64, d_64, sizeof(d_64));
    g6_send_cmd(0x65, d_65, sizeof(d_65));
    g6_send_cmd(0x66, d_66, sizeof(d_66));
    g6_send_cmd(0x67, d_67, sizeof(d_67));
    g6_send_cmd(0x68, d_68, sizeof(d_68));
    g6_send_cmd(0x60, d_60, sizeof(d_60));
    g6_send_cmd(0x63, d_63, sizeof(d_63));
    g6_send_cmd(0x69, d_69, sizeof(d_69));
    g6_send_cmd(0x6B, d_6b, sizeof(d_6b));
    g6_send_cmd(0x7A, d_7a, sizeof(d_7a));
    g6_send_cmd(0x7B, d_7b, sizeof(d_7b));
    for (uint8_t cmd = 0xD1; cmd <= 0xD6; cmd++) {
        g6_send_cmd(cmd, s_g6_gamma, sizeof(s_g6_gamma));
    }
    g6_send_cmd(0x11, NULL, 0);
    bsp_mdelay(150);
    g6_send_cmd(0x29, NULL, 0);
    bsp_mdelay(35);
}

static void spi_3wire_cfg_gpios(uint32_t board_rev)
{
    uint32_t val;

    s_cs_pin = (board_rev == EPASS_BOARD_REV_0_2 || board_rev == EPASS_BOARD_REV_0_3) ? 3U : 11U;

    /* Enable PIO clock */
    REG32(CCU_BUS_CLK_GATING2) |= BIT(19);

    /* PD19 (SCL) -> gpio_out */
    val = REG32(PIO_PD_CFG2);
    val &= ~(0x7UL << 12);
    val |= (0x1UL << 12);
    REG32(PIO_PD_CFG2) = val;

    /* PE4 (SDA) -> gpio_out */
    val = REG32(PIO_PE_CFG0);
    val &= ~(0x7UL << 16);
    val |= (0x1UL << 16);
    REG32(PIO_PE_CFG0) = val;

    /* CS pin -> gpio_out */
    if (s_cs_pin == 3U) {
        val = REG32(PIO_PE_CFG0);
        val &= ~(0x7UL << 12);
        val |= (0x1UL << 12);
        REG32(PIO_PE_CFG0) = val;
    } else {
        val = REG32(PIO_PE_CFG1);
        val &= ~(0x7UL << 12);
        val |= (0x1UL << 12);
        REG32(PIO_PE_CFG1) = val;
    }
}

static void st7701_run_init_seq(uint32_t board_rev, uint32_t screen_type)
{
    spi_3wire_cfg_gpios(board_rev);

    if (screen_type == EPASS_SCREEN_HG4274) {
        g6_run_init_seq();
        return;
    }

    spi_gpio_set_cs(1);
    spi_gpio_set_scl(0);
    spi_gpio_set_sda(0);
    bsp_mdelay(1);

    const uint16_t *seq = s_seq_laowu_hsd;
    if (screen_type == EPASS_SCREEN_BOE) {
        seq = s_seq_boe;
    } else if (screen_type == EPASS_SCREEN_BOE_035) {
        seq = s_seq_boe_035;
    } else if (screen_type == EPASS_SCREEN_HSD_NV3052) {
        seq = s_seq_hsd_nv3052;
    }
    for (size_t i = 0; seq[i] != OP_END; ) {
        uint16_t op = seq[i++];
        switch (op) {
        case OP_BEGIN_WRITE:
            spi_gpio_set_cs(0);
            bsp_udelay(1);
            break;
        case OP_END_WRITE:
            spi_gpio_set_cs(1);
            bsp_udelay(2);
            break;
        case OP_CMD:
            st7701_write_9bit(0, (uint8_t)seq[i++]);
            break;
        case OP_DATA:
            st7701_write_9bit(1, (uint8_t)seq[i++]);
            break;
        case OP_DELAY: {
            uint32_t ms = seq[i++];
            bsp_mdelay(ms);
            break;
        }
        default:
            break;
        }
    }
}

static void tcon0_vsync_isr(uint32_t irq, void *arg)
{
    BaseType_t woken = pdFALSE;
    (void)irq;
    (void)arg;

    uint32_t st = REG32(TCON_GINT0);
    if (st & BIT(15)) {
        REG32(TCON_GINT0) = st & ~BIT(15); /* Clear TCON0 VBlank pending (W0C on sun4i) */
        s_vsync_count++;
        if (s_vsync_sem != NULL) {
            xSemaphoreGiveFromISR(s_vsync_sem, &woken);
        }
    }
    portYIELD_FROM_ISR(woken);
}

/* ---------- ArkEPass B0.1 SSD2828 24-bit SPI MIPI Bridge (800x1280 LCD10) ----------
 * Exact pinout & verified sequence from buildroot-epass-b01 0015-ssd2828-b01-24bit.patch:
 *   CSX=PE7, SDI=PE8, SCK=PE9, SDO=PE10 (in), RESET=PA2 (active high, low->high pulse) */

static inline void ssd2828_set_cs(int v)  { if (v) REG32(PIO_PE_DAT) |= BIT(7); else REG32(PIO_PE_DAT) &= ~BIT(7); bsp_udelay(2); }
static inline void ssd2828_set_sda(int v) { if (v) REG32(PIO_PE_DAT) |= BIT(8); else REG32(PIO_PE_DAT) &= ~BIT(8); }
static inline void ssd2828_set_sck(int v) { if (v) REG32(PIO_PE_DAT) |= BIT(9); else REG32(PIO_PE_DAT) &= ~BIT(9); }
static inline int  ssd2828_get_sdo(void)  { return (REG32(PIO_PE_DAT) & BIT(10)) ? 1 : 0; }
static inline void ssd2828_set_rst(int v) { if (v) REG32(PIO_PA_DAT) |= BIT(2); else REG32(PIO_PA_DAT) &= ~BIT(2); }

static void ssd2828_cfg_gpios(bool keep_rst_high)
{
    uint32_t v;
    REG32(CCU_BUS_CLK_GATING2) |= BIT(19);
    /* Pre-load idle HIGH levels before switching pins to output so a live SSD2828 never glitches */
    if (keep_rst_high) {
        REG32(PIO_PA_DAT) |= BIT(2);
    }
    REG32(PIO_PE_DAT) |= BIT(7) | BIT(8) | BIT(9);
    /* PA2 = output (RESET) */
    v = REG32(PIO_PA_CFG0);
    v &= ~(0x7UL << 8);
    v |= (0x1UL << 8);
    REG32(PIO_PA_CFG0) = v;
    /* PE7 = output (CSX) */
    v = REG32(PIO_PE_CFG0);
    v &= ~(0x7UL << 28);
    v |= (0x1UL << 28);
    REG32(PIO_PE_CFG0) = v;
    /* PE8 = output (SDI), PE9 = output (SCK), PE10 = input (SDO) */
    v = REG32(PIO_PE_CFG1);
    v &= ~0x00000FFFUL;
    v |= (0x1UL << 0) | (0x1UL << 4) | (0x0UL << 8);
    REG32(PIO_PE_CFG1) = v;
}

static void ssd2828_send_bits24(uint32_t val, int count)
{
    for (int bit = count - 1; bit >= 0; bit--) {
        ssd2828_set_sck(0);
        ssd2828_set_sda((val & (1UL << bit)) ? 1 : 0);
        bsp_udelay(1);
        ssd2828_set_sck(1);
        bsp_udelay(1);
    }
}

static void ssd2828_write_reg24(uint8_t reg, uint16_t val)
{
    ssd2828_set_cs(0);
    ssd2828_send_bits24(0x700000UL | reg, 24);
    ssd2828_set_cs(1);
    ssd2828_set_cs(0);
    ssd2828_send_bits24(0x720000UL | val, 24);
    ssd2828_set_cs(1);
}

static void ssd2828_write_data24(uint16_t val)
{
    ssd2828_set_cs(0);
    ssd2828_send_bits24(0x720000UL | val, 24);
    ssd2828_set_cs(1);
}

static uint16_t ssd2828_read_reg24(uint8_t reg)
{
    uint16_t val = 0;
    ssd2828_set_cs(0);
    ssd2828_send_bits24(0x700000UL | reg, 24);
    ssd2828_set_cs(1);
    ssd2828_set_cs(0);
    ssd2828_send_bits24(0x73UL, 8);
    for (int bit = 0; bit < 16; bit++) {
        ssd2828_set_sck(0);
        bsp_udelay(1);
        ssd2828_set_sck(1);
        bsp_udelay(1);
        val = (uint16_t)((val << 1) | (uint16_t)ssd2828_get_sdo());
    }
    ssd2828_set_cs(1);
    return val;
}

uint16_t bsp_disp_ssd2828_read_reg(uint8_t reg)
{
    ssd2828_cfg_gpios(true);
    return ssd2828_read_reg24(reg);
}

bool bsp_disp_probe_ssd2828(void)
{
    uint32_t save_pa_cfg = REG32(PIO_PA_CFG0);
    uint32_t save_pa_dat = REG32(PIO_PA_DAT);
    uint32_t save_pe_cfg0 = REG32(PIO_PE_CFG0);
    uint32_t save_pe_cfg1 = REG32(PIO_PE_CFG1);
    uint32_t save_pe_dat = REG32(PIO_PE_DAT);

    ssd2828_cfg_gpios(true);
    ssd2828_set_cs(1);
    ssd2828_set_sck(1);
    ssd2828_set_sda(1);

    /* Non-destructive read first: if already awake from Bootloader, avoid pulsing PA2 */
    uint16_t id = ssd2828_read_reg24(0xB0);
    if (id == 0x2828U) {
        return true;
    }

    ssd2828_set_rst(0);
    bsp_mdelay(10);
    ssd2828_set_rst(1);
    bsp_mdelay(10);

    id = ssd2828_read_reg24(0xB0);
    if (id == 0x2828U) {
        return true;
    }

    /* Not an SSD2828 board: restore original GPIO state cleanly */
    REG32(PIO_PA_DAT)  = save_pa_dat;
    REG32(PIO_PA_CFG0) = save_pa_cfg;
    REG32(PIO_PE_DAT)  = save_pe_dat;
    REG32(PIO_PE_CFG0) = save_pe_cfg0;
    REG32(PIO_PE_CFG1) = save_pe_cfg1;
    return false;
}

static void ssd2828_init_b01(void)
{
    ssd2828_cfg_gpios(false);
    ssd2828_set_cs(1);
    ssd2828_set_sck(1);
    ssd2828_set_sda(1);
    ssd2828_set_rst(0);
    bsp_mdelay(10);
    ssd2828_set_rst(1);
    bsp_mdelay(10);

    (void)ssd2828_read_reg24(0xB0);

    ssd2828_write_reg24(0xB1, 0x0614);
    ssd2828_write_reg24(0xB2, 0x1646);
    ssd2828_write_reg24(0xB3, 0x1046);
    ssd2828_write_reg24(0xB4, 800);
    ssd2828_write_reg24(0xB5, 1280);
    ssd2828_write_reg24(0xB6, 0xA009);
    ssd2828_write_reg24(0xDB, 0x0098);
    ssd2828_write_reg24(0xDE, 0x0003);
    ssd2828_write_reg24(0xB7, 0x0302);
    ssd2828_write_reg24(0xBA, 0xC45E);
    ssd2828_write_reg24(0xB8, 0x0000);
    ssd2828_write_reg24(0xBB, 0x0007);
    ssd2828_write_reg24(0xB9, 0x0001);
    bsp_mdelay(150);

    /* Sleep Out (0x11) + Display On (0x29) */
    ssd2828_write_reg24(0xB7, 0x0302);
    ssd2828_write_reg24(0xBC, 0x0001);
    ssd2828_write_reg24(0xBF, 0x0011);
    bsp_mdelay(150);
    ssd2828_write_reg24(0xBC, 0x0001);
    ssd2828_write_reg24(0xBF, 0x0029);
    bsp_mdelay(200);

    /* ILI9881 unlock & video path config */
    ssd2828_write_reg24(0xB7, 0x0702);
    ssd2828_write_reg24(0xC0, 0x0000);
    ssd2828_write_reg24(0xBC, 0x0004);
    ssd2828_write_reg24(0xBF, 0x98FF);
    ssd2828_write_data24(0x0181);
    ssd2828_write_reg24(0xB7, 0x0302);
    ssd2828_write_reg24(0xC0, 0x0000);
    ssd2828_write_reg24(0xBC, 0x0002);
    ssd2828_write_reg24(0xBF, 0x0A22);
    bsp_mdelay(10);

    /* Enable RGB-to-DSI video stream */
    ssd2828_write_reg24(0xB7, 0x024B);
}

static void disp_configure_lcd_pins(bool has_de)
{
    uint32_t val;

    /* PD1..PD7 -> func 2 (preserve PD0) */
    val = REG32(PIO_PD_CFG0);
    val &= ~0xFFFFFFF0UL;
    val |= 0x22222220UL;
    REG32(PIO_PD_CFG0) = val;

    /* PD8..PD11, PD13..PD15 -> func 2 (preserve PD12) */
    val = REG32(PIO_PD_CFG1);
    val &= ~0xFFF0FFFFUL;
    val |= 0x22202222UL;
    REG32(PIO_PD_CFG1) = val;

    /* PD16..PD18, PD20..PD21 -> func 2; PD19 -> func 2 (DE) only when has_de (B0.1 LCD10) */
    val = REG32(PIO_PD_CFG2);
    if (has_de) {
        val &= ~0x00FFFFFFUL;
        val |= 0x00222222UL;
    } else {
        val &= ~0x00FF0FFFUL;
        val |= 0x00220222UL;
    }
    REG32(PIO_PD_CFG2) = val;
}

static void disp_clocks_init(uint32_t screen_type)
{
    /* PLL_VIDEO integer mode: f = 24 MHz * (pll_n + 1) / (pll_m + 1).
     *  - LCD10 SSD2828 (800x1280): exact ref_b01 U-Boot 0023 clock:
     *      N=89 (reg 88), M=7 (reg 6) -> 305.142 MHz / 4 = 76.2857 MHz (60.01 Hz)
     *  - HG4274 G6 (360x640):      336 MHz (N=14, M=1) / 16 = 21.000 MHz (60.00 Hz)
     *  - ST7701/BOE/HSD:           240 MHz (N=10, M=1) / div */
    uint32_t pll_n = 9UL;
    uint32_t pll_m = 0UL;
    if (screen_type == EPASS_SCREEN_LCD10_SSD2828) {
        pll_n = 88UL;
        pll_m = 6UL;
    } else if (screen_type == EPASS_SCREEN_HG4274) {
        pll_n = 13UL;
    }
    REG32(CCU_PLL_VIDEO_CTRL) = BIT(31) | BIT(24) | (pll_n << 8) | pll_m;
    for (uint32_t i = 0; i < 100000U; i++) {
        if (REG32(CCU_PLL_VIDEO_CTRL) & BIT(28)) {
            break;
        }
    }

    /* Reset DEBE and LCD */
    REG32(CCU_BUS_SOFT_RST1) &= ~(BIT(4) | BIT(12));
    bsp_udelay(10);
    REG32(CCU_BUS_SOFT_RST1) |= BIT(4) | BIT(12);

    /* Enable DRAM & Bus gates for DEBE and LCD */
    REG32(CCU_DRAM_CLK_GATE) |= BIT(26);
    REG32(CCU_BUS_CLK_GATING1) |= BIT(4) | BIT(12);

    /* DEBE mod clock = pll-periph (600 MHz) / 2 = 300 MHz */
    REG32(CCU_DE_BE_CLK) = BIT(31) | (2UL << 24) | 1UL;

    /* LCD ch0 clock = pll-video */
    REG32(CCU_LCD_CH0_CLK) = BIT(31) | (0UL << 24);
}

int bsp_disp_init(uint32_t board_rev, uint32_t screen_type, bool swap_br)
{
    if (s_vsync_sem == NULL) {
        s_vsync_sem = xSemaphoreCreateBinaryStatic(&s_vsync_sem_buf);
    }

    bool is_lcd10 = (screen_type == EPASS_SCREEN_LCD10_SSD2828);
    bool is_hg4274 = (screen_type == EPASS_SCREEN_HG4274);

    /* Match buildroot-epass-b01 srgn,live-scanout handover:
     * If Bootloader already brought up B0.1 SSD2828 + 800x1280 @ 76.2857 MHz TCON0 cleanly,
     * preserve the live TCON0 + SSD2828 DSI link instead of pulsing PA2 reset while 76 MHz
     * RGB clocks are active and then cutting PCLK via CCU_BUS_SOFT_RST1. */
    bool live_lcd10 = false;
    if (is_lcd10 &&
        (REG32(CCU_BUS_CLK_GATING1) & (BIT(4) | BIT(12))) == (BIT(4) | BIT(12)) &&
        (REG32(TCON_GCTL) & BIT(31)) != 0U &&
        (REG32(TCON0_CTL) & BIT(31)) != 0U &&
        REG32(TCON0_BASIC0) == ((799U << 16) | 1279U) &&
        REG32(TCON0_DCLK) == ((0xFUL << 28) | 4U) &&
        (REG32(CCU_PLL_VIDEO_CTRL) & 0x00007F0FUL) == ((88UL << 8) | 6UL)) {
        ssd2828_cfg_gpios(true);
        if (ssd2828_read_reg24(0xB0) == 0x2828U &&
            ssd2828_read_reg24(0xB7) == 0x024BU) {
            live_lcd10 = true;
        }
    }

    if (live_lcd10) {
        s_panel_w = 800U;
        s_panel_h = 1280U;
        s_yflip = false;
        bsp_dram_qos_set_for_panel(s_panel_w);
        memset(s_layers, 0, sizeof(s_layers));

        /* Quiet existing DEBE layers atomically at VBlank without resetting TCON0/SSD2828 */
        REG32(DEBE_REGBUFFCTL) = BIT(1);
        REG32(DEBE_MODCTL) = BIT(0) | BIT(1);
        REG32(DEBE_BACKCOLOR) = 0x00000000UL;
        REG32(DEBE_DISSIZE) = ((1280U - 1U) << 16) | (800U - 1U);
        REG32(DEBE_REGBUFFCTL) = BIT(1) | BIT(0);
        bsp_mdelay(20);

        for (uint32_t i = 0; i < 256U; i++) {
            uint32_t c = 0xFF000000UL | (i << 16) | (i << 8) | i;
            s_palette[i] = c;
            REG32(DEBE_LAY_PALETTE(i)) = c;
        }
        /* Native RGB565 panel: disable TCON 5-6-5 FRM dithering to avoid 4x4 grain on flat dark areas */
        REG32(TCON_FRM_CTL) = 0U;
        bsp_disp_set_swap_br(swap_br);

        s_vsync_count = 0;
        bsp_intc_register(SUNIV_IRQ_TCON0, tcon0_vsync_isr, NULL);
        bsp_intc_enable(SUNIV_IRQ_TCON0);
        REG32(TCON_GINT0) = BIT(31);
        return 0;
    }

    /* 1. For B0.1 SSD2828 cold/full init, ensure TCON0 is OFF & RGB lines tristated BEFORE
     *    resetting SSD2828 so DSI PLL locks cleanly with zero spurious PCLK transitions
     *    (exact U-Boot 0015 -> 0007/0023 sequence).
     *    For HG4274 (GC9503), silence any live TCON0 before reset & SPI init too. */
    if (is_lcd10 || is_hg4274) {
        if (REG32(CCU_BUS_CLK_GATING1) & BIT(4)) {
            REG32(TCON_GINT0) = 0U;
            REG32(TCON0_CTL) = 0U;
            REG32(TCON_GCTL) = 0U;
            REG32(TCON0_IO_TRI) = 0xFFFFFFFFUL;
        }
        if (is_lcd10) {
            ssd2828_init_b01();
        }
    }

    /* 2. Reset & clock DEBE + TCON0 */
    disp_clocks_init(screen_type);
    disp_configure_lcd_pins(is_lcd10);

    /* Select panel timings */
    uint32_t hact = DISP_PANEL_WIDTH, vact = DISP_PANEL_HEIGHT;
    uint32_t htotal = 528U, hbp = 84U, hsync = 6U;
    uint32_t vtotal = 669U, vbp = 13U, vsync = 4U;
    uint32_t dclk_div = 10U; /* 240 MHz / 10 = 24 MHz */
    uint32_t clk_delay = 28U;
    s_yflip = false;
    if (is_lcd10) {
        /* ArkEPass B0.1 10" LCD10 via SSD2828: 800x1280, 960x1324 @ 76.2857 MHz (60.01 Hz) */
        hact = 800U; vact = 1280U;
        htotal = 800U + 70U + 20U + 70U; hbp = 70U + 20U; hsync = 20U;
        vtotal = 1280U + 16U + 6U + 22U; vbp = 22U + 6U;  vsync = 6U;
        dclk_div = 4U; /* 305.142 MHz / 4 = 76.2857 MHz */
        clk_delay = 30U; /* min(vtotal - vact - 2, 30) */
    } else if (screen_type == EPASS_SCREEN_HG4274) {
        /* HG4274 G6 (srgn,hg4274-rot): 21 MHz, 360x640, 528x663 (~59.99 Hz), scanout-yflip.
         * Vertical blanking is 23 lines (663-640); clamp start_delay to vtotal-vact-2 = 21. */
        hact = 360U; vact = 640U;
        htotal = 360U + 78U + 6U + 84U; hbp = 84U + 6U; hsync = 6U;
        vtotal = 640U + 16U + 2U + 5U;  vbp = 5U + 2U;  vsync = 2U;
        dclk_div = 16U; /* 336 MHz / 16 = 21.000 MHz */
        clk_delay = 21U;
        s_yflip = true;
    } else if (screen_type == EPASS_SCREEN_BOE_035) {
        hact = 720U; vact = 1280U;
        htotal = 720U + 45U + 4U + 45U; hbp = 45U + 4U; hsync = 4U;
        vtotal = 1280U + 30U + 8U + 20U; vbp = 20U + 8U; vsync = 8U;
        dclk_div = 4U; /* 240 MHz / 4 = 60 MHz */
    } else if (screen_type == EPASS_SCREEN_HSD_NV3052) {
        hact = 720U; vact = 1280U;
        htotal = 720U + 46U + 10U + 36U; hbp = 36U + 10U; hsync = 10U;
        vtotal = 1280U + 16U + 5U + 5U; vbp = 5U + 5U; vsync = 5U;
        dclk_div = 6U; /* 240 MHz / 6 = 40 MHz */
    }
    s_panel_w = hact;
    s_panel_h = vact;
    bsp_dram_qos_set_for_panel(s_panel_w);
    memset(s_layers, 0, sizeof(s_layers));

    /* 2. Init DEBE (0x01E60000) — match ref_b01 0023 & sun4i_backend: disable autoload
     *    (BIT(1)) so all layer geometry/buffer updates latch atomically on VBlank. */
    for (uint32_t off = 0x800; off < 0x1000; off += 4U) {
        REG32(SUNIV_DEBE_BASE + off) = 0;
    }
    /* Default opaque grayscale ramp in DEBE C8 palette SRAM (+0x1000) */
    for (uint32_t i = 0; i < 256U; i++) {
        uint32_t c = 0xFF000000UL | (i << 16) | (i << 8) | i;
        s_palette[i] = c;
        REG32(DEBE_LAY_PALETTE(i)) = c;
    }
    REG32(DEBE_MODCTL) = BIT(0);
    REG32(DEBE_REGBUFFCTL) = BIT(1); /* AUTOLOAD_DIS */
    REG32(DEBE_BACKCOLOR) = 0x00000000UL;
    REG32(DEBE_DISSIZE) = ((vact - 1U) << 16) | (hact - 1U);
    REG32(DEBE_REGBUFFCTL) = BIT(1) | BIT(0); /* Latch initial DISSIZE + BACKCOLOR */
    REG32(DEBE_MODCTL) = BIT(0) | BIT(1);     /* DEBE_EN | START_CTL */

    /* 3. Init TCON0 (0x01C0C000) */
    REG32(TCON_GCTL) = 0;
    REG32(TCON_GINT0) = 0;

    /* RGB565 dithering: keep for 24/32-bit ARGB8888 panels; disable on B0.1 native RGB565
     * so DEBE bit-replication doesn't trigger bogus 4x4 temporal dithering on flat dark colors. */
    REG32(TCON0_FRM_SEED_PR) = 0x11111111UL;
    REG32(TCON0_FRM_SEED_PG) = 0x11111111UL;
    REG32(TCON0_FRM_SEED_PB) = 0x11111111UL;
    REG32(TCON0_FRM_SEED_LR) = 0x11111111UL;
    REG32(TCON0_FRM_SEED_LG) = 0x11111111UL;
    REG32(TCON0_FRM_SEED_LB) = 0x11111111UL;
    REG32(TCON0_FRM_TBL0) = 0x01010000UL;
    REG32(TCON0_FRM_TBL1) = 0x15151111UL;
    REG32(TCON0_FRM_TBL2) = 0x57575555UL;
    REG32(TCON0_FRM_TBL3) = 0x7F7F7777UL;
    REG32(TCON_FRM_CTL) = (is_lcd10 || screen_type == EPASS_SCREEN_HG4274) ? 0UL : (BIT(31) | BIT(6) | BIT(4));

    REG32(TCON0_DCLK) = (0xFUL << 28) | dclk_div;

    /* Timings from panel-simple.c */
    REG32(TCON0_BASIC0) = ((hact - 1U) << 16) | (vact - 1U);
    REG32(TCON0_BASIC1) = ((htotal - 1U) << 16) | (hbp - 1U);
    REG32(TCON0_BASIC2) = ((vtotal * 2U) << 16) | (vbp - 1U);
    REG32(TCON0_BASIC3) = ((hsync - 1U) << 16) | (vsync - 1U);
    REG32(TCON0_HV_IF) = 0;
    REG32(TCON0_IO_POL) = 0;

    /* For HG4274 (GC9503), keep TCON0 disabled and RGB bus tristated while running
     * 3-wire SPI init so 21 MHz RGB toggling cannot couple into CS/SCL/SDA and GC9503
     * finishes gamma/timing setup before pixel scanout starts. */
    if (is_hg4274) {
        REG32(TCON0_CTL) = 0U;
        REG32(TCON_GCTL) = 0U;
        REG32(TCON0_IO_TRI) = 0xFFFFFFFFUL;
        st7701_run_init_seq(board_rev, screen_type);
    }

    REG32(TCON0_IO_TRI) = 0;

    uint32_t tcon0_ctl = BIT(31) | ((clk_delay & 0x1FU) << 4) | (swap_br ? BIT(23) : 0UL);
    REG32(TCON0_CTL) = tcon0_ctl;
    REG32(TCON_GCTL) = BIT(31); /* Global TCON enable, IOMAP=TCON0 */

    /* Enable VBlank IRQ (SUNIV_IRQ_TCON0 = 29) */
    s_vsync_count = 0;
    bsp_intc_register(SUNIV_IRQ_TCON0, tcon0_vsync_isr, NULL);
    bsp_intc_enable(SUNIV_IRQ_TCON0);
    REG32(TCON_GINT0) = BIT(31); /* VBLANK_ENABLE(0) */

    /* 4. Run ST7701 SPI init sequence (SSD2828 & HG4274 already initialized before TCON0 above) */
    if (!is_lcd10 && !is_hg4274) {
        st7701_run_init_seq(board_rev, screen_type);
    }
    return 0;
}

void bsp_disp_set_swap_br(bool swap_br)
{
    uint32_t reg = REG32(TCON0_CTL);
    if (swap_br) {
        reg |= BIT(23);
    } else {
        reg &= ~BIT(23);
    }
    REG32(TCON0_CTL) = reg;
}

void bsp_disp_set_io_pol(uint32_t io_pol)
{
    REG32(TCON0_IO_POL) = io_pol;
}

uint32_t bsp_disp_get_io_pol(void)
{
    return REG32(TCON0_IO_POL);
}

void bsp_disp_set_lcd_drv(uint32_t level)
{
    uint32_t lvl = level & 3UL;
    uint32_t drv0 = REG32(PIO_PD_DRV0);
    uint32_t drv1 = REG32(PIO_PD_DRV1);

    /* PD1..PD11, PD13..PD15 (2 bits/pin, preserve PD0 and PD12) */
    for (uint32_t pin = 1U; pin <= 15U; pin++) {
        if (pin == 12U) {
            continue;
        }
        uint32_t shift = pin * 2U;
        drv0 &= ~(3UL << shift);
        drv0 |= (lvl << shift);
    }
    /* PD16..PD18, PD20..PD21 (2 bits/pin, preserve PD19) */
    for (uint32_t pin = 16U; pin <= 21U; pin++) {
        if (pin == 19U) {
            continue;
        }
        uint32_t shift = (pin - 16U) * 2U;
        drv1 &= ~(3UL << shift);
        drv1 |= (lvl << shift);
    }
    REG32(PIO_PD_DRV0) = drv0;
    REG32(PIO_PD_DRV1) = drv1;
}

void bsp_disp_hg4274_send_cmd(uint32_t board_rev, uint8_t cmd, const uint8_t *data, size_t len)
{
    spi_3wire_cfg_gpios(board_rev);
    g6_send_cmd(cmd, data, len);
}

void bsp_disp_get_panel_size(uint32_t *out_w, uint32_t *out_h)
{
    if (out_w) *out_w = s_panel_w;
    if (out_h) *out_h = s_panel_h;
}

void bsp_disp_get_safe_size(uint32_t *out_w, uint32_t *out_h)
{
    uint32_t w = (s_panel_w == DISP_PANEL_WIDTH) ? DISP_SAFE_WIDTH : (s_panel_w ? s_panel_w : DISP_SAFE_WIDTH);
    uint32_t h = s_panel_h ? s_panel_h : DISP_SAFE_HEIGHT;
    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
}

uint32_t bsp_disp_get_safe_offset_x(void)
{
    return (s_panel_w == DISP_PANEL_WIDTH) ? DISP_SAFE_OFFSET_X : 0U;
}

static void layer_program_addr_and_geom(int layer)
{
    const disp_layer_snapshot_t *ls = &s_layers[layer];
    if (ls->w == 0U || ls->h == 0U) {
        return;
    }

    int32_t hw_y = s_yflip ? ((int32_t)s_panel_h - ls->y - (int32_t)ls->h) : ls->y;
    REG32(DEBE_LAYSIZE(layer)) = ((ls->h - 1U) << 16) | (ls->w - 1U);
    REG32(DEBE_LAYCOOR(layer)) = (((uint32_t)hw_y & 0xFFFFU) << 16) | ((uint32_t)ls->x & 0xFFFFU);

    int32_t lw = (int32_t)(ls->pitch_bytes * 8U);
    REG32(DEBE_LAYLINEWIDTH(layer)) = s_yflip ? (uint32_t)(-lw) : (uint32_t)lw;

    if (ls->dma_buf != NULL) {
        uintptr_t phys = (uintptr_t)ls->dma_buf;
        if (s_yflip && ls->h > 1U) {
            phys += (uintptr_t)(ls->h - 1U) * (uintptr_t)ls->pitch_bytes;
        }
        uint32_t rel = (phys >= 0x80000000UL) ? (uint32_t)(phys - 0x80000000UL) : (uint32_t)phys;
        uint32_t lo = rel << 3;
        uint32_t hi = rel >> 29;

        REG32(DEBE_LAYFB_L32ADD(layer)) = lo;
        uint32_t h4 = REG32(DEBE_LAYFB_H4ADD);
        h4 &= ~(0xFUL << (layer * 8));
        h4 |= (hi & 0xFUL) << (layer * 8);
        REG32(DEBE_LAYFB_H4ADD) = h4;
    }
}

void bsp_disp_set_yflip(bool enable)
{
    if (s_yflip == enable) {
        return;
    }
    s_yflip = enable;
    for (int l = 1; l <= 3; l++) {
        if (s_layers[l].w > 0U && s_layers[l].h > 0U) {
            layer_program_addr_and_geom(l);
        }
    }
    if (s_hwc_state.enabled) {
        hwc_apply_hw();
    } else {
        bsp_disp_commit();
    }
}

bool bsp_disp_get_yflip(void)
{
    return s_yflip;
}

void bsp_disp_layer_config(int layer, int zpos, disp_pixfmt_t fmt,
                           uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                           uint32_t pitch_bytes, const void *dma_buf,
                           uint8_t global_alpha, bool use_global_alpha)
{
    if (layer < 0 || layer > 3 || w == 0U || h == 0U) {
        return;
    }

    s_layers[layer].zpos = zpos;
    s_layers[layer].fmt = fmt;
    s_layers[layer].x = (int32_t)x;
    s_layers[layer].y = (int32_t)y;
    s_layers[layer].w = w;
    s_layers[layer].h = h;
    s_layers[layer].pitch_bytes = pitch_bytes;
    if (dma_buf != NULL) {
        s_layers[layer].dma_buf = dma_buf;
    }
    s_layers[layer].global_alpha = global_alpha;
    s_layers[layer].use_global_alpha = use_global_alpha;

    layer_program_addr_and_geom(layer);

    uint32_t att0 = ((uint32_t)(zpos & 0x3) << 10); /* PRISEL */
    /* Suniv DEBE blends between Pipe 0 (zpos 0: opaque video) and Pipe 1
     * (zpos >= 1 or C8 palette carrying per-entry alpha). */
    if (zpos >= 1 || fmt == DISP_FMT_C8) {
        att0 |= BIT(15); /* LAY_PIPESEL = Pipe 1 */
    }
    if (fmt == DISP_FMT_C8) {
        att0 |= DEBE_ATT0_WORKMOD_PALETTE;
    }
    if (use_global_alpha) {
        att0 |= ((uint32_t)global_alpha << 24) | BIT(0);
    }
    REG32(DEBE_ATTCTL0(layer)) = att0;
    REG32(DEBE_ATTCTL1(layer)) = ((uint32_t)fmt & 0x0FU) << 8;
}

void bsp_disp_layer_set_addr(int layer, const void *dma_buf)
{
    if (layer < 0 || layer > 3 || dma_buf == NULL) {
        return;
    }
    s_layers[layer].dma_buf = dma_buf;
    if (s_yflip && s_layers[layer].w > 0U && s_layers[layer].h > 0U) {
        layer_program_addr_and_geom(layer);
        return;
    }
    uintptr_t phys = (uintptr_t)dma_buf;
    uint32_t rel = (phys >= 0x80000000UL) ? (uint32_t)(phys - 0x80000000UL) : (uint32_t)phys;
    uint32_t lo = rel << 3;
    uint32_t hi = rel >> 29;

    REG32(DEBE_LAYFB_L32ADD(layer)) = lo;
    uint32_t h4 = REG32(DEBE_LAYFB_H4ADD);
    h4 &= ~(0xFUL << (layer * 8));
    h4 |= (hi & 0xFUL) << (layer * 8);
    REG32(DEBE_LAYFB_H4ADD) = h4;
}

void bsp_disp_layer_set_pos(int layer, int32_t x, int32_t y)
{
    if (layer < 0 || layer > 3) {
        return;
    }
    s_layers[layer].x = x;
    s_layers[layer].y = y;
    int32_t hw_y = (s_yflip && s_layers[layer].h > 0U)
        ? ((int32_t)s_panel_h - y - (int32_t)s_layers[layer].h) : y;
    REG32(DEBE_LAYCOOR(layer)) =
        (((uint32_t)hw_y & 0xFFFFU) << 16) | ((uint32_t)x & 0xFFFFU);
}

void bsp_disp_layer_set_alpha(int layer, uint8_t alpha)
{
    if (layer < 0 || layer > 3) {
        return;
    }
    s_layers[layer].global_alpha = alpha;
    s_layers[layer].use_global_alpha = (alpha < 255U);
    uint32_t att0 = REG32(DEBE_ATTCTL0(layer));
    att0 &= ~((0xFFUL << 24) | BIT(0));
    if (alpha < 255U) {
        att0 |= ((uint32_t)alpha << 24) | BIT(0);
    }
    REG32(DEBE_ATTCTL0(layer)) = att0;
}

void bsp_disp_layer_enable(int layer, bool enable)
{
    if (layer < 0 || layer > 3) {
        return;
    }
    taskENTER_CRITICAL();
    s_layers[layer].enabled = enable;
    uint32_t m = REG32(DEBE_MODCTL);
    if (enable) {
        m |= BIT(8 + layer);
    } else {
        m &= ~BIT(8 + layer);
    }
    REG32(DEBE_MODCTL) = m;
    taskEXIT_CRITICAL();
}

bool bsp_disp_layer_get_snapshot(int layer, disp_layer_snapshot_t *out)
{
    if (layer < 0 || layer > 3 || !out) {
        return false;
    }
    *out = s_layers[layer];
    return true;
}

void bsp_disp_set_palette(const uint32_t argb[256])
{
    if (!argb) {
        return;
    }
    for (uint32_t i = 0; i < 256U; i++) {
        s_palette[i] = argb[i];
        REG32(DEBE_LAY_PALETTE(i)) = argb[i];
    }
}

void bsp_disp_get_palette(uint32_t out_argb[256])
{
    if (!out_argb) {
        return;
    }
    memcpy(out_argb, s_palette, sizeof(s_palette));
}

static void hwc_apply_hw(void)
{
    if (!s_hwc_state.enabled) {
        taskENTER_CRITICAL();
        REG32(DEBE_MODCTL) &= ~DEBE_MODCTL_HWC_EN;
        taskEXIT_CRITICAL();
        bsp_disp_commit();
        return;
    }

    /* Place in top-right of the visible safe window (360x640 on 384x640 panel) */
    uint32_t vis_w = (s_panel_w == DISP_PANEL_WIDTH) ? DISP_SAFE_WIDTH : s_panel_w;
    uint32_t vis_h = s_panel_h;
    int32_t x = (int32_t)vis_w - (int32_t)DISP_HWC_W - 8;
    int32_t y = s_yflip ? ((int32_t)vis_h - (int32_t)DISP_HWC_H - 8) : 8;
    if (x < 0) x = 0;
    if (y < 0) y = 0;

    static uint32_t pat[DISP_HWC_WORDS];
    bsp_hwc_battery_render_bitmap(pat, s_hwc_state.percent, s_hwc_state.charging,
                                  s_hwc_state.show_percent, s_yflip);

    /* 64x64 1bpp: Ysize=01<<4, Xsize=01<<2, bpp=00 */
    REG32(DEBE_HWCFBCTL) = (1UL << 4) | (1UL << 2);
    REG32(DEBE_HWCCTL) = (((uint32_t)y & 0x7FFU) << 16) | ((uint32_t)x & 0x7FFU);
    REG32(DEBE_HWC_PALETTE(0)) = 0x00000000UL;
    REG32(DEBE_HWC_PALETTE(1)) = s_hwc_state.color;

    for (uint32_t i = 0; i < DISP_HWC_WORDS; i++) {
        REG32(DEBE_HWC_PATTERN(i)) = pat[i];
    }

    taskENTER_CRITICAL();
    REG32(DEBE_MODCTL) |= DEBE_MODCTL_HWC_EN;
    taskEXIT_CRITICAL();
    bsp_disp_commit();
}

void bsp_disp_hwc_battery_set(bool enable, int percent, bool charging,
                              bool show_percent, uint32_t argb_color)
{
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    s_hwc_state.enabled = enable;
    s_hwc_state.percent = percent;
    s_hwc_state.charging = charging;
    s_hwc_state.show_percent = show_percent;
    s_hwc_state.color = (argb_color != 0U) ? argb_color : 0xFFFFFFFFUL;
    hwc_apply_hw();
}

void bsp_disp_hwc_battery_get(bool *enabled, int *percent, bool *charging,
                              bool *show_percent, uint32_t *argb_color)
{
    if (enabled) *enabled = s_hwc_state.enabled;
    if (percent) *percent = s_hwc_state.percent;
    if (charging) *charging = s_hwc_state.charging;
    if (show_percent) *show_percent = s_hwc_state.show_percent;
    if (argb_color) *argb_color = s_hwc_state.color;
}

void bsp_disp_commit(void)
{
    REG32(DEBE_REGBUFFCTL) = BIT(1) | BIT(0);
}

bool bsp_disp_wait_vsync(uint32_t timeout_ms)
{
    if (s_vsync_sem == NULL || xTaskGetSchedulerState() != taskSCHEDULER_RUNNING) {
        return false;
    }
    /* Consume any stale pending flag first, then wait for next frame */
    (void)xSemaphoreTake(s_vsync_sem, 0);
    return (xSemaphoreTake(s_vsync_sem, pdMS_TO_TICKS(timeout_ms)) == pdTRUE);
}

uint32_t bsp_disp_get_vsync_count(void)
{
    return s_vsync_count;
}

void bsp_disp_draw_test_pattern(uint16_t *rgb565_fb, uint32_t w, uint32_t h)
{
    if (!rgb565_fb) {
        return;
    }
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            uint16_t c;
            /* 4px white border to verify 360x640 centering */
            if (x < 4U || x >= w - 4U || y < 4U || y >= h - 4U) {
                c = 0xFFFFU;
            } else if (y < h / 4U) {
                c = 0xF800U; /* Pure Red */
            } else if (y < h / 2U) {
                c = 0x07E0U; /* Pure Green */
            } else if (y < (3U * h) / 4U) {
                c = 0x001FU; /* Pure Blue */
            } else {
                /* Grayscale gradient + Rhodes cyan bar */
                uint32_t g = (x * 31U) / w;
                c = (y > (7U * h) / 8U) ? 0x07FFU : (uint16_t)((g << 11) | (g << 6) | g);
            }
            rgb565_fb[y * w + x] = c;
        }
    }
}

/* ---------- DEFE (Display Engine Front-End) for Cedrus MB32 NV12 ---------- */

static const uint32_t s_defe_vert_coef[32] = {
    0x00004000, 0x000140ff, 0x00033ffe, 0x00043ffd,
    0x00063efc, 0xff083dfc, 0x000a3bfb, 0xff0d39fb,
    0xff0f37fb, 0xff1136fa, 0xfe1433fb, 0xfe1631fb,
    0xfd192ffb, 0xfd1c2cfb, 0xfd1f29fb, 0xfc2127fc,
    0xfc2424fc, 0xfc2721fc, 0xfb291ffd, 0xfb2c1cfd,
    0xfb2f19fd, 0xfb3116fe, 0xfb3314fe, 0xfa3611ff,
    0xfb370fff, 0xfb390dff, 0xfb3b0a00, 0xfc3d08ff,
    0xfc3e0600, 0xfd3f0400, 0xfe3f0300, 0xff400100,
};

static const uint32_t s_defe_horz_coef[64] = {
    0x40000000, 0x00000000, 0x40fe0000, 0x0000ff03,
    0x3ffd0000, 0x0000ff05, 0x3ffc0000, 0x0000ff06,
    0x3efb0000, 0x0000ff08, 0x3dfb0000, 0x0000ff09,
    0x3bfa0000, 0x0000fe0d, 0x39fa0000, 0x0000fe0f,
    0x38fa0000, 0x0000fe10, 0x36fa0000, 0x0000fe12,
    0x33fa0000, 0x0000fd16, 0x31fa0000, 0x0000fd18,
    0x2ffa0000, 0x0000fd1a, 0x2cfa0000, 0x0000fc1e,
    0x29fa0000, 0x0000fc21, 0x27fb0000, 0x0000fb23,
    0x24fb0000, 0x0000fb26, 0x21fb0000, 0x0000fb29,
    0x1ffc0000, 0x0000fa2b, 0x1cfc0000, 0x0000fa2e,
    0x19fd0000, 0x0000fa30, 0x16fd0000, 0x0000fa33,
    0x14fd0000, 0x0000fa35, 0x11fe0000, 0x0000fa37,
    0x0ffe0000, 0x0000fa39, 0x0dfe0000, 0x0000fa3b,
    0x0afe0000, 0x0000fa3e, 0x08ff0000, 0x0000fb3e,
    0x06ff0000, 0x0000fb40, 0x05ff0000, 0x0000fc40,
    0x03ff0000, 0x0000fd41, 0x01ff0000, 0x0000fe42,
};

static const uint32_t s_defe_chroma_horz_coef[64] = {
    0x36050000, 0x00000005, 0x36030000, 0x00000007,
    0x36020000, 0x00000008, 0x36010000, 0x00000009,
    0x35000000, 0x0000000b, 0x33000000, 0x0000000d,
    0x32000000, 0x0000000e, 0x30000000, 0x00000010,
    0x2e000000, 0x00000012, 0x2d000000, 0x00000013,
    0x2b000000, 0x00000015, 0x29000000, 0x00000017,
    0x27000000, 0x00000019, 0x26000000, 0x0000001a,
    0x24000000, 0x0000001c, 0x22000000, 0x0000001e,
    0x20000000, 0x00000020, 0x1e000000, 0x00000022,
    0x1c000000, 0x00000024, 0x1a000000, 0x00000026,
    0x19000000, 0x00000027, 0x17000000, 0x00000029,
    0x15000000, 0x0000002b, 0x13000000, 0x0000002d,
    0x12000000, 0x0000002e, 0x10000000, 0x00000030,
    0x0e000000, 0x00000032, 0x0d000000, 0x00000033,
    0x0b000000, 0x00000035, 0x09000000, 0x00000136,
    0x08000000, 0x00000236, 0x06000000, 0x00000337,
};

static const uint32_t s_defe_bt601_coef[12] = {
    0x04a8, 0x1e70, 0x1cbf, 0x0878,
    0x04a8, 0x0000, 0x0662, 0x3211,
    0x04a8, 0x0812, 0x0000, 0x2eb1,
};

static bool s_defe_inited = false;
static bool s_defe_streaming = false;
static uint32_t s_defe_last_sw = 0, s_defe_last_sh = 0;
static uint32_t s_defe_last_cx = 0xFFFFFFFFU, s_defe_last_cy = 0xFFFFFFFFU;
static uint32_t s_defe_last_dx = 0xFFFFFFFFU, s_defe_last_dy = 0xFFFFFFFFU;
static uint32_t s_defe_last_dw = 0, s_defe_last_dh = 0;
static uint32_t s_defe_last_stride = 0;

static void defe_init_once(void)
{
    if (s_defe_inited) {
        return;
    }

    /* Reset & clock DEFE: match 0024-sun4i-frontend-suniv-defe-mod-clock.patch
     * (use PLL_VIDEO/1 on wide >=640 panels when PLL_VIDEO >= 300 MHz, else PLL_PER/2 = 300 MHz) */
    REG32(CCU_BUS_SOFT_RST1) &= ~BIT(14);
    bsp_udelay(10);
    REG32(CCU_DRAM_CLK_GATE) |= BIT(24);
    REG32(CCU_BUS_CLK_GATING1) |= BIT(14);
    if (s_panel_w >= 640U) {
        REG32(CCU_DE_FE_CLK) = BIT(31) | (0UL << 24) | 0UL; /* pll-video / 1 (305 MHz on B0.1) */
    } else {
        REG32(CCU_DE_FE_CLK) = BIT(31) | (2UL << 24) | 1UL; /* pll-periph / 2 = 300 MHz */
    }
    REG32(CCU_BUS_SOFT_RST1) |= BIT(14);
    bsp_udelay(10);

    /* Enable DEFE, ensure BIST (BIT(31)) cleared */
    REG32(DEFE_EN_REG) = BIT(0);

    /* Suniv single-buffer filter init before loading video FIR coefs */
    REG32(DEFE_FRM_CTRL_REG) |= BIT(23); /* COEF_ACCESS_CTRL */
    for (uint32_t t = 0; t < 10000U; t++) {
        if (REG32(DEFE_STATUS_REG) & BIT(11)) {
            break;
        }
    }
    for (uint32_t i = 0; i < 32U; i++) {
        uint32_t c = s_defe_vert_coef[i];
        REG32(DEFE_CH0_HORZCOEF0(i)) = c;
        REG32(DEFE_CH0_VERTCOEF(i))  = c;
        REG32(DEFE_CH1_HORZCOEF0(i)) = c;
        REG32(DEFE_CH1_VERTCOEF(i))  = c;
    }
    REG32(DEFE_FRM_CTRL_REG) &= ~BIT(23);

    /* Load luma/chroma FIR coefficients */
    for (uint32_t i = 0; i < 32U; i++) {
        REG32(DEFE_CH0_HORZCOEF0(i)) = s_defe_horz_coef[2U * i];
        REG32(DEFE_CH1_HORZCOEF0(i)) = s_defe_chroma_horz_coef[2U * i];
        REG32(DEFE_CH0_HORZCOEF1(i)) = s_defe_horz_coef[2U * i + 1U];
        REG32(DEFE_CH1_HORZCOEF1(i)) = s_defe_chroma_horz_coef[2U * i + 1U];
        REG32(DEFE_CH0_VERTCOEF(i))  = s_defe_vert_coef[i];
        REG32(DEFE_CH1_VERTCOEF(i))  = s_defe_vert_coef[i];
    }
    REG32(DEFE_FRM_CTRL_REG) |= BIT(1); /* COEF_RDY */

    /* Phase parameters for suniv multi-planar YUV420 (NV12) */
    REG32(DEFE_CH0_HORZPHASE_REG)  = 0x00000000UL;
    REG32(DEFE_CH1_HORZPHASE_REG)  = 0x000FC000UL;
    REG32(DEFE_CH0_VERTPHASE0_REG) = 0x00000000UL;
    REG32(DEFE_CH1_VERTPHASE0_REG) = 0x000FC000UL;
    REG32(DEFE_CH0_VERTPHASE1_REG) = 0x00000000UL;
    REG32(DEFE_CH1_VERTPHASE1_REG) = 0x000FC000UL;

    /* BT.601 YUV -> RGB CSC enabled */
    for (uint32_t i = 0; i < 12U; i++) {
        REG32(DEFE_CSC_COEF_REG(i)) = s_defe_bt601_coef[i];
    }
    REG32(DEFE_BYPASS_REG) = 0U;

    /* Input: MB32_SEMIPLANAR (6<<8) | YUV420 (2<<4) | UV (0), Output: XRGB8888 (2) */
    REG32(DEFE_INPUT_FMT_REG)  = (6UL << 8) | (2UL << 4) | 0UL;
    REG32(DEFE_OUTPUT_FMT_REG) = 2UL;

    s_defe_inited = true;
}

static const void *s_defe_last_y_dma = NULL;
static const void *s_defe_last_uv_dma = NULL;
static uint8_t    *s_defe_yflip_buf[2] = { NULL, NULL };
static size_t      s_defe_yflip_cap = 0U;
static uint32_t    s_defe_yflip_idx = 0U;

static void mb32_plane_yflip(const uint8_t *src, uint8_t *dst, uint32_t tiles_x, uint32_t rows)
{
    for (uint32_t sy = 0; sy < rows; sy++) {
        uint32_t dy = rows - 1U - sy;
        const uint8_t *sp = src + ((sy >> 5) * tiles_x) * 1024U + (sy & 31U) * 32U;
        uint8_t *dp = dst + ((dy >> 5) * tiles_x) * 1024U + (dy & 31U) * 32U;
        for (uint32_t tx = 0; tx < tiles_x; tx++) {
            memcpy(dp + tx * 1024U, sp + tx * 1024U, 32U);
        }
    }
}

int bsp_disp_video_set_fb_crop(uint32_t buf_w, uint32_t buf_h,
                               uint32_t crop_x, uint32_t crop_y,
                               uint32_t crop_w, uint32_t crop_h,
                               uint32_t dst_x, uint32_t dst_y,
                               uint32_t dst_w, uint32_t dst_h,
                               uint32_t tiled_stride,
                               const void *y_dma, const void *uv_dma)
{
    if (!y_dma || !uv_dma || buf_w == 0U || buf_h == 0U ||
        crop_w == 0U || crop_h == 0U ||
        dst_w == 0U || dst_h == 0U || tiled_stride < 32U || (tiled_stride & 31U) != 0U) {
        return -1;
    }

    /* Sanitize crop rectangle to even YUV420 coordinates inside buffer bounds */
    crop_x &= ~1U;
    crop_y &= ~1U;
    if (crop_x >= buf_w) crop_x = 0U;
    if (crop_y >= buf_h) crop_y = 0U;
    if (crop_x + crop_w > buf_w) crop_w = buf_w - crop_x;
    if (crop_y + crop_h > buf_h) crop_h = buf_h - crop_y;
    if (crop_w < 2U || crop_h < 2U) {
        return -1;
    }

    /* Clamp destination rect to physical panel bounds (e.g. 384x640 video on 360x640 HG4274) */
    if (s_panel_w > 0U) {
        if (dst_x >= s_panel_w) dst_x = 0U;
        if (dst_x + dst_w > s_panel_w) dst_w = s_panel_w - dst_x;
    }
    if (s_panel_h > 0U) {
        if (dst_y >= s_panel_h) dst_y = 0U;
        if (dst_y + dst_h > s_panel_h) dst_h = s_panel_h - dst_y;
    }

    const void *feed_y = y_dma;
    const void *feed_uv = uv_dma;
    uint32_t eff_crop_x = crop_x;
    uint32_t eff_crop_y = crop_y;
    uint32_t eff_stride = tiled_stride;

    if (s_yflip) {
        bool hw_flipped = false;
#ifndef EPASS_BOOTLOADER_BUILD
        /* Fast path: VE MPEG SDROT hardware vertical mirror (~1.5 ms vs 25-45 ms CPU memcpy) */
        if (buf_w >= 16U && buf_h >= 16U) {
            uint32_t st_stride = 0U, st_uv_off = 0U, st_sz = 0U;
            bsp_cedrus_st12_layout(buf_w, buf_h, &st_stride, &st_uv_off, &st_sz);
            if (tiled_stride == st_stride &&
                (const uint8_t *)uv_dma == (const uint8_t *)y_dma + st_uv_off &&
                st_sz > 0U) {
                if (st_sz > s_defe_yflip_cap) {
                    for (int i = 0; i < 2; i++) {
                        if (s_defe_yflip_buf[i]) {
                            bsp_dma_pool_free(s_defe_yflip_buf[i]);
                            s_defe_yflip_buf[i] = NULL;
                        }
                    }
                    s_defe_yflip_cap = 0U;
                    s_defe_yflip_idx = 0U;
                    s_defe_yflip_buf[0] = (uint8_t *)bsp_dma_pool_alloc(st_sz, 4096U);
                    if (s_defe_yflip_buf[0]) {
                        s_defe_yflip_buf[1] = (uint8_t *)bsp_dma_pool_alloc(st_sz, 4096U);
                        s_defe_yflip_cap = st_sz;
                    }
                }
                uint8_t *dst_buf = s_defe_yflip_buf[s_defe_yflip_idx];
                if (!dst_buf) {
                    dst_buf = s_defe_yflip_buf[0];
                }
                if (dst_buf &&
                    bsp_cedrus_sdrot(y_dma, dst_buf, buf_w, buf_h, 0U, false, true) == 0) {
                    uint32_t sdrot_h = (buf_h + 15U) & ~15U;
                    feed_y = dst_buf;
                    feed_uv = dst_buf + st_uv_off;
                    eff_stride = st_stride;
                    if (sdrot_h >= crop_y + crop_h) {
                        eff_crop_y = (sdrot_h - (crop_y + crop_h)) & ~1U;
                    }
                    if (s_defe_yflip_buf[1]) {
                        s_defe_yflip_idx ^= 1U;
                    }
                    hw_flipped = true;
                }
            }
        }
#endif
        if (!hw_flipped) {
            /* Fallback: CPU tile-row mirror (used in bootloader or non-contiguous UV) */
            uint32_t tiles_x = tiled_stride / 32U;
            uint32_t y_tiles_y = (buf_h + 31U) / 32U;
            uint32_t uv_rows = (buf_h + 1U) / 2U;
            uint32_t uv_tiles_y = (uv_rows + 31U) / 32U;
            size_t y_sz = (size_t)tiles_x * y_tiles_y * 1024U;
            size_t uv_sz = (size_t)tiles_x * uv_tiles_y * 1024U;
            size_t need = y_sz + uv_sz;
            if (need > s_defe_yflip_cap) {
                for (int i = 0; i < 2; i++) {
                    if (s_defe_yflip_buf[i]) {
                        bsp_dma_pool_free(s_defe_yflip_buf[i]);
                        s_defe_yflip_buf[i] = NULL;
                    }
                }
                s_defe_yflip_cap = 0U;
                s_defe_yflip_idx = 0U;
                s_defe_yflip_buf[0] = (uint8_t *)bsp_dma_pool_alloc(need, 4096U);
                if (s_defe_yflip_buf[0]) {
                    s_defe_yflip_buf[1] = (uint8_t *)bsp_dma_pool_alloc(need, 4096U);
                    s_defe_yflip_cap = need;
                }
            }
            uint8_t *dst_buf = s_defe_yflip_buf[s_defe_yflip_idx];
            if (!dst_buf) {
                dst_buf = s_defe_yflip_buf[0];
            }
            if (dst_buf) {
                mb32_plane_yflip((const uint8_t *)y_dma, dst_buf, tiles_x, buf_h);
                mb32_plane_yflip((const uint8_t *)uv_dma, dst_buf + y_sz, tiles_x, uv_rows);
                feed_y = dst_buf;
                feed_uv = dst_buf + y_sz;
                if (buf_h >= crop_y + crop_h) {
                    eff_crop_y = (buf_h - (crop_y + crop_h)) & ~1U;
                }
                if (s_defe_yflip_buf[1]) {
                    s_defe_yflip_idx ^= 1U;
                }
            }
        }
        if (dst_y + dst_h <= s_panel_h) {
            dst_y = s_panel_h - dst_y - dst_h;
        }
    }

    bool geom_changed = (crop_w != s_defe_last_sw || crop_h != s_defe_last_sh ||
                         dst_w != s_defe_last_dw || dst_h != s_defe_last_dh);
    bool stride_changed = (crop_w != s_defe_last_sw || eff_stride != s_defe_last_stride ||
                           eff_crop_x != s_defe_last_cx || eff_crop_y != s_defe_last_cy);

    /* Allwinner suniv DEFE wedges to black if INSIZE/OUTSIZE/LINESTRD/TB_OFF are altered
     * while FRM_START is streaming (e.g. switching 360x640 <-> 384x640 videos).
     * Quiet DEBE Layer 0 for one VSync and cleanly reset DEFE before reprogramming. */
    if (s_defe_inited && (geom_changed || stride_changed)) {
        bsp_disp_layer_enable(0, false);
        bsp_disp_commit();
        (void)bsp_disp_wait_vsync(25U);
        REG32(DEFE_FRM_CTRL_REG) = 0U;
        REG32(DEFE_EN_REG) = 0U;
        s_defe_inited = false;
        s_defe_streaming = false;
        s_defe_last_sw = 0U;
        s_defe_last_sh = 0U;
        s_defe_last_cx = 0xFFFFFFFFU;
        s_defe_last_cy = 0xFFFFFFFFU;
        s_defe_last_dw = 0U;
        s_defe_last_dh = 0U;
        s_defe_last_dx = 0xFFFFFFFFU;
        s_defe_last_dy = 0xFFFFFFFFU;
        s_defe_last_stride = 0U;
        geom_changed = true;
        stride_changed = true;
    }

    defe_init_once();
    s_defe_last_y_dma = y_dma;
    s_defe_last_uv_dma = uv_dma;

    uint32_t tiles_x = eff_stride >> 5;
    uint32_t y_tile_off = ((eff_crop_y >> 5) * tiles_x + (eff_crop_x >> 5)) * 1024U;
    uint32_t uv_y = eff_crop_y >> 1;
    uint32_t uv_tile_off = ((uv_y >> 5) * tiles_x + (eff_crop_x >> 5)) * 1024U;

    uintptr_t y_phys = (uintptr_t)feed_y + y_tile_off;
    uintptr_t uv_phys = (uintptr_t)feed_uv + uv_tile_off;
    uint32_t y_rel = (y_phys >= 0x80000000UL) ? (uint32_t)(y_phys - 0x80000000UL) : (uint32_t)y_phys;
    uint32_t uv_rel = (uv_phys >= 0x80000000UL) ? (uint32_t)(uv_phys - 0x80000000UL) : (uint32_t)uv_phys;

    if (stride_changed) {
        uint32_t linestrd = (eff_stride - 31U) * 32U;
        uint32_t y_x0 = eff_crop_x & 31U;
        uint32_t y_y0 = eff_crop_y & 31U;
        uint32_t y_x1 = (eff_crop_x + crop_w - 1U) & 31U;
        uint32_t uv_x0 = eff_crop_x & 31U;
        uint32_t uv_y0 = uv_y & 31U;
        uint32_t uv_x1 = (eff_crop_x + ((crop_w + 1U) & ~1U) - 1U) & 31U;
        REG32(DEFE_LINESTRD0_REG) = linestrd;
        REG32(DEFE_LINESTRD1_REG) = linestrd;
        REG32(DEFE_TB_OFF0_REG) = (y_x1 << 16) | (y_y0 << 8) | y_x0;
        REG32(DEFE_TB_OFF1_REG) = (uv_x1 << 16) | (uv_y0 << 8) | uv_x0;
        s_defe_last_stride = eff_stride;
        s_defe_last_cx = eff_crop_x;
        s_defe_last_cy = eff_crop_y;
    }

    REG32(DEFE_BUF_ADDR0_REG) = y_rel;
    REG32(DEFE_BUF_ADDR1_REG) = uv_rel;

    if (geom_changed) {
        uint32_t cw = (crop_w + 1U) / 2U;
        uint32_t ch = (crop_h + 1U) / 2U;

        REG32(DEFE_CH0_INSIZE_REG)   = ((crop_h - 1U) << 16) | (crop_w - 1U);
        REG32(DEFE_CH1_INSIZE_REG)   = ((ch - 1U) << 16) | (cw - 1U);
        REG32(DEFE_CH0_OUTSIZE_REG)  = ((dst_h - 1U) << 16) | (dst_w - 1U);
        REG32(DEFE_CH1_OUTSIZE_REG)  = ((dst_h - 1U) << 16) | (dst_w - 1U);
        REG32(DEFE_CH0_HORZFACT_REG) = (crop_w << 16) / dst_w;
        REG32(DEFE_CH1_HORZFACT_REG) = (cw << 16) / dst_w;
        REG32(DEFE_CH0_VERTFACT_REG) = (crop_h << 16) / dst_h;
        REG32(DEFE_CH1_VERTFACT_REG) = (ch << 16) / dst_h;

        REG32(DEBE_LAYSIZE(0)) = ((dst_h - 1U) << 16) | (dst_w - 1U);
        s_defe_last_sw = crop_w;
        s_defe_last_sh = crop_h;
        s_defe_last_dw = dst_w;
        s_defe_last_dh = dst_h;
    }

    bool pos_changed = (dst_x != s_defe_last_dx || dst_y != s_defe_last_dy);
    if (pos_changed) {
        REG32(DEBE_LAYCOOR(0)) = ((dst_y & 0xFFFFU) << 16) | (dst_x & 0xFFFFU);
        s_defe_last_dx = dst_x;
        s_defe_last_dy = dst_y;
    }

    /* Hot frame flip: only assert REG_RDY_EN (BIT0) so DEFE latches new Y/UV
     * addresses cleanly at the next VBlank without re-triggering FRM_START or
     * colliding with LVGL's DEBE_REGBUFFCTL commits. */
    if (!s_defe_streaming) {
        REG32(DEFE_FRM_CTRL_REG) |= BIT(0) | BIT(16);
        s_defe_streaming = true;
    } else {
        REG32(DEFE_FRM_CTRL_REG) |= BIT(0);
    }

    bool debe_l0_active = ((REG32(DEBE_MODCTL) & BIT(8)) != 0U);
    if (geom_changed || pos_changed || !debe_l0_active) {
        /* Bind DEBE Layer 0 to DEFE output: zpos=0, LAY_VDOEN=BIT(1), XRGB8888 (9<<8) */
        REG32(DEBE_ATTCTL0(0)) = (0UL << 10) | BIT(1);
        REG32(DEBE_ATTCTL1(0)) = (9UL << 8);
        taskENTER_CRITICAL();
        REG32(DEBE_MODCTL) |= BIT(8);
        taskEXIT_CRITICAL();
        REG32(DEBE_REGBUFFCTL) = BIT(1) | BIT(0);
    }
    return 0;
}

int bsp_disp_video_set_fb(uint32_t src_w, uint32_t src_h,
                          uint32_t dst_x, uint32_t dst_y,
                          uint32_t dst_w, uint32_t dst_h,
                          uint32_t tiled_stride,
                          const void *y_dma, const void *uv_dma)
{
    return bsp_disp_video_set_fb_crop(src_w, src_h,
                                      0U, 0U, src_w, src_h,
                                      dst_x, dst_y, dst_w, dst_h,
                                      tiled_stride, y_dma, uv_dma);
}

void bsp_disp_video_enable(bool enable)
{
    bsp_disp_layer_enable(0, enable);
    bsp_disp_commit();
}

void bsp_disp_video_release_scratch(void)
{
    if (s_defe_inited || s_defe_streaming || s_defe_yflip_buf[0] || s_defe_yflip_buf[1]) {
        bsp_disp_layer_enable(0, false);
        bsp_disp_commit();
        (void)bsp_disp_wait_vsync(25U);
        REG32(DEFE_FRM_CTRL_REG) = 0U;
        REG32(DEFE_EN_REG) = 0U;
        s_defe_inited = false;
        s_defe_streaming = false;
        s_defe_last_sw = 0U;
        s_defe_last_sh = 0U;
        s_defe_last_cx = 0xFFFFFFFFU;
        s_defe_last_cy = 0xFFFFFFFFU;
        s_defe_last_dw = 0U;
        s_defe_last_dh = 0U;
        s_defe_last_dx = 0xFFFFFFFFU;
        s_defe_last_dy = 0xFFFFFFFFU;
        s_defe_last_stride = 0U;
        s_defe_last_y_dma = NULL;
        s_defe_last_uv_dma = NULL;
    }
    for (int i = 0; i < 2; i++) {
        if (s_defe_yflip_buf[i]) {
            bsp_dma_pool_free(s_defe_yflip_buf[i]);
            s_defe_yflip_buf[i] = NULL;
        }
    }
    s_defe_yflip_cap = 0U;
    s_defe_yflip_idx = 0U;
}

bool bsp_disp_video_get_state(uint32_t *src_w, uint32_t *src_h,
                              uint32_t *dst_x, uint32_t *dst_y,
                              uint32_t *dst_w, uint32_t *dst_h,
                              uint32_t *tiled_stride,
                              const void **y_dma, const void **uv_dma)
{
    if (!s_defe_inited || !s_defe_last_y_dma || !s_defe_last_uv_dma) {
        return false;
    }
    if (src_w) *src_w = s_defe_last_sw;
    if (src_h) *src_h = s_defe_last_sh;
    if (dst_x) *dst_x = s_defe_last_dx;
    if (dst_y) *dst_y = s_defe_last_dy;
    if (dst_w) *dst_w = s_defe_last_dw;
    if (dst_h) *dst_h = s_defe_last_dh;
    if (tiled_stride) *tiled_stride = s_defe_last_stride;
    if (y_dma) *y_dma = s_defe_last_y_dma;
    if (uv_dma) *uv_dma = s_defe_last_uv_dma;
    return (REG32(DEBE_MODCTL) & BIT(8)) != 0U;
}

void bsp_disp_fill_tiled_nv12_black(void *buf, uint32_t tiled_stride,
                                    uint32_t uv_offset, uint32_t total_bytes)
{
    (void)tiled_stride;
    if (!buf || uv_offset >= total_bytes) {
        return;
    }
    memset(buf, 0x10, uv_offset);
    memset((uint8_t *)buf + uv_offset, 0x80, total_bytes - uv_offset);
}

#endif /* !EPASS_HOST_TEST */
