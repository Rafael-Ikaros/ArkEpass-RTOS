#include "overlay/pass_theme.h"
#include <lvgl/lvgl.h>
#include <stdio.h>
#include <stdlib.h>

#define EVA_AMBER      0xffff9818u
#define EVA_VOID       0xff050608u
#define EVA_PANEL      0xff0d1016u
#define EVA_CRIMSON    0xffe81928u
#define EVA_CYAN       0xff3be8ffu
#define EVA_GREEN      0xff8ee845u
#define EVA_DIM_GREEN  0xff1a4814u
#define EVA_WHITE      0xffeef5fcu
#define EVA_GRID       0xff333d4eu
#define EVA_DARK_AMBER 0xff7a4408u
#define EVA_GHOST_RED  0xff2a0a08u
#define EVA_GHOST_GRN  0xff0e2a0cu

static int eva_sine(int angle, int amplitude)
{
    return lv_trigo_sin(angle) * amplitude / LV_TRIGO_SIN_MAX;
}

static uint32_t eva_ink_on(uint32_t bg)
{
    int luma = ((bg >> 16) & 255) * 3 + ((bg >> 8) & 255) * 6 + (bg & 255);
    return luma > 1250 ? EVA_VOID : EVA_WHITE;
}

/* Draw crisp diagonal NERV hazard stripes inside [x, x+w) x [y, y+h). */
static void eva_hazard_bar(fbdraw_fb_t *fb, int x, int y, int w, int h,
                           int pitch, uint32_t c_a, uint32_t c_b)
{
    if (w <= 0 || h <= 0 || pitch < 2) return;
    int px0 = S(x), py0 = S(y), pw = S(w), ph = S(h);
    int sp = S(pitch);
    if (sp < 2) sp = 2;
    int half = sp / 2;
    for (int row = 0; row < ph; ++row) {
        int col = 0;
        while (col < pw) {
            int phase = (col + row) % sp;
            bool is_a = phase < half;
            int run = is_a ? (half - phase) : (sp - phase);
            if (col + run > pw) run = pw - col;
            fbdraw_rect_t seg = { px0 + col, py0 + row, run, 1 };
            fbdraw_fill_rect(fb, &seg, is_a ? c_a : c_b);
            col += run;
        }
    }
}

/* Draw hollow rectangular border of given logical thickness. */
static void eva_frame_rect(fbdraw_fb_t *fb, int x, int y, int w, int h, int bw, uint32_t color)
{
    if (w <= 0 || h <= 0 || bw <= 0) return;
    theme_box(fb, x, y, w, bw, color);
    theme_box(fb, x, y + h - bw, w, bw, color);
    theme_box(fb, x, y, bw, h, color);
    theme_box(fb, x + w - bw, y, bw, h, color);
}

/* Draw bold industrial L-brackets at all 4 corners of [x, x+w) x [y, y+h). */
static void eva_corner_brackets(fbdraw_fb_t *fb, int x, int y, int w, int h,
                                int arm, int thick, uint32_t color)
{
    /* Top-left */
    theme_box(fb, x, y, arm, thick, color);
    theme_box(fb, x, y, thick, arm, color);
    /* Top-right */
    theme_box(fb, x + w - arm, y, arm, thick, color);
    theme_box(fb, x + w - thick, y, thick, arm, color);
    /* Bottom-left */
    theme_box(fb, x, y + h - thick, arm, thick, color);
    theme_box(fb, x, y + h - arm, thick, arm, color);
    /* Bottom-right */
    theme_box(fb, x + w - arm, y + h - thick, arm, thick, color);
    theme_box(fb, x + w - thick, y + h - arm, thick, arm, color);
}

/* Pure-integer 7-segment LED renderer with unlit dark ghost '8' segments.
 * Bits: a(0)=top, b(1)=top-right, c(2)=bot-right, d(3)=bot, e(4)=bot-left, f(5)=top-left, g(6)=mid. */
static uint8_t eva_7seg_mask(char ch)
{
    switch (ch) {
    case '0': return 0x3Fu;
    case '1': return 0x06u;
    case '2': return 0x5Bu;
    case '3': return 0x4Fu;
    case '4': return 0x66u;
    case '5': return 0x6Du;
    case '6': return 0x7Du;
    case '7': return 0x07u;
    case '8': return 0x7Fu;
    case '9': return 0x6Fu;
    case '-': return 0x40u;
    default:  return 0x00u;
    }
}

static void eva_draw_7seg_digit(fbdraw_fb_t *fb, int x, int y, int w, int h, int t,
                                char ch, uint32_t fg, uint32_t ghost)
{
    if (w < 4 || h < 7 || t < 1) return;
    int mid = y + (h - t) / 2;
    int hw = w - 2 * t;
    if (hw < 2) hw = 2;
    int vh_top = mid - (y + t);
    int vh_bot = (y + h - t) - (mid + t);
    if (vh_top < 1) vh_top = 1;
    if (vh_bot < 1) vh_bot = 1;

    uint8_t lit = eva_7seg_mask(ch);
    /* Pass 0 draws dark unlit ghost '8'; pass 1 lights active segments. */
    for (int pass = 0; pass < 2; ++pass) {
        uint8_t mask = (pass == 0) ? 0x7Fu : lit;
        uint32_t col = (pass == 0) ? ghost : fg;
        if (!mask || !col) continue;
        if (mask & 0x01u) theme_box(fb, x + t, y, hw, t, col);                   /* a */
        if (mask & 0x02u) theme_box(fb, x + w - t, y + t, t, vh_top, col);       /* b */
        if (mask & 0x04u) theme_box(fb, x + w - t, mid + t, t, vh_bot, col);     /* c */
        if (mask & 0x08u) theme_box(fb, x + t, y + h - t, hw, t, col);           /* d */
        if (mask & 0x10u) theme_box(fb, x, mid + t, t, vh_bot, col);             /* e */
        if (mask & 0x20u) theme_box(fb, x, y + t, t, vh_top, col);               /* f */
        if (mask & 0x40u) theme_box(fb, x + t, mid, hw, t, col);                 /* g */
    }
}

static void eva_draw_7seg_str(fbdraw_fb_t *fb, int x, int y, int dw, int dh, int thick,
                              int gap, const char *s, uint32_t fg, uint32_t ghost)
{
    if (!s) return;
    int cx = x;
    int dot_s = thick > 1 ? thick : 2;
    for (const char *p = s; *p; ++p) {
        char ch = *p;
        if ((ch >= '0' && ch <= '9') || ch == '-') {
            eva_draw_7seg_digit(fb, cx, y, dw, dh, thick, ch, fg, ghost);
            cx += dw + gap;
        } else if (ch == ':') {
            int dy1 = y + dh / 3 - dot_s / 2;
            int dy2 = y + (dh * 2) / 3 - dot_s / 2;
            theme_box(fb, cx + 1, dy1, dot_s, dot_s, fg);
            theme_box(fb, cx + 1, dy2, dot_s, dot_s, fg);
            cx += dot_s + 2 + gap;
        } else if (ch == '.') {
            theme_box(fb, cx, y + dh - dot_s, dot_s, dot_s, fg);
            cx += dot_s + gap;
        } else if (ch == '%') {
            int pw = dw > 7 ? 7 : dw;
            theme_box(fb, cx, y + 1, 2, 2, fg);
            theme_box(fb, cx + pw - 2, y + dh - 3, 2, 2, fg);
            theme_line(fb, cx + pw - 1, y + 1, cx + 1, y + dh - 2, 1, fg);
            cx += pw + gap;
        } else {
            cx += dw / 2 + gap;
        }
    }
}

/* Top HUD recessed activity-limit / telemetry 7-segment LED bezel (120 x 23). */
static void eva_top_timer_bezel(fbdraw_fb_t *fb, int x, int y, int t_ms, uint32_t tint)
{
    theme_box(fb, x, y, 118, 23, EVA_VOID);
    eva_frame_rect(fb, x, y, 118, 23, 1, EVA_DARK_AMBER);
    theme_box(fb, x + 2, y + 2, 2, 19, EVA_CRIMSON);
    theme_text(fb, x + 6, y + 6, 22, 9, "LMT", tint, THEME_LEFT);

    int elapsed_cs = (t_ms > 0) ? ((t_ms / 10) % 30000) : 0;
    int rem = 29999 - elapsed_cs;
    int mm = rem / 6000;
    int ss = (rem / 100) % 60;
    int cs = rem % 100;
    char buf[12];
    snprintf(buf, sizeof(buf), "%02d:%02d:%02d", mm, ss, cs);

    /* 6*9 + 2*4 + 7*2 = 76 px, comfortably fits inside [x+30 .. x+114] */
    uint32_t led_col = (tint == EVA_AMBER) ? EVA_AMBER : tint;
    if ((t_ms / 500) % 6 == 5) led_col = EVA_CRIMSON;
    eva_draw_7seg_str(fb, x + 32, y + 4, 9, 15, 2, 2, buf, led_col, EVA_GHOST_RED);
}

/* Draw Direction-A solid high-contrast interlocking MAGI 3-core triad (B2 / M1 / C3). */
static void eva_magi_triad(fbdraw_fb_t *fb, int x, int y, uint32_t tint)
{
    theme_box(fb, x, y, 108, 40, EVA_VOID);
    eva_frame_rect(fb, x, y, 108, 40, 1, EVA_GRID);
    eva_corner_brackets(fb, x, y, 108, 40, 6, 1, tint);

    /* Inter-core glowing bus traces behind central hub */
    theme_box(fb, x + 53, y + 17, 2, 12, EVA_CYAN);
    theme_box(fb, x + 36, y + 24, 36, 1, tint);

    /* Top center core: B2 (solid electric-cyan chamfered block + inverted black label) */
    theme_box(fb, x + 28, y + 3, 52, 15, EVA_CYAN);
    theme_box(fb, x + 28, y + 3, 3, 3, EVA_VOID);
    theme_box(fb, x + 77, y + 3, 3, 3, EVA_VOID);
    theme_box(fb, x + 28, y + 15, 3, 3, EVA_VOID);
    theme_box(fb, x + 77, y + 15, 3, 3, EVA_VOID);
    theme_text(fb, x + 32, y + 4, 44, 12, "B2", EVA_VOID, THEME_CENTER);

    /* Bottom-left core: M1 (solid luminous amber chamfered block + inverted black label) */
    theme_box(fb, x + 5, y + 21, 46, 16, tint);
    theme_box(fb, x + 47, y + 21, 4, 4, EVA_VOID);
    theme_box(fb, x + 5, y + 34, 3, 3, EVA_VOID);
    theme_text(fb, x + 8, y + 22, 38, 12, "M1", eva_ink_on(tint), THEME_CENTER);

    /* Bottom-right core: C3 (solid crimson chamfered block + inverted black label) */
    theme_box(fb, x + 57, y + 21, 46, 16, EVA_CRIMSON);
    theme_box(fb, x + 57, y + 21, 4, 4, EVA_VOID);
    theme_box(fb, x + 100, y + 34, 3, 3, EVA_VOID);
    theme_text(fb, x + 62, y + 22, 38, 12, "C3", EVA_VOID, THEME_CENTER);

    /* Central interlocking micro hub */
    theme_box(fb, x + 51, y + 18, 6, 6, EVA_VOID);
    theme_box(fb, x + 52, y + 19, 4, 4, EVA_CYAN);
}

/* Draw real-time dual-harmonic A.T. Field / Sync Rate oscilloscope + live green 7-seg readout. */
static void eva_scope_window(fbdraw_fb_t *fb, int x, int y, int t_ms, uint32_t tint)
{
    const int sw = 114;
    const int sh = 61;

    theme_box(fb, x, y, sw, sh, EVA_VOID);
    eva_frame_rect(fb, x, y, sw, sh, 1, tint);

    /* Top header strip with live green 7-segment sync ratio (e.g. 98.4%) */
    theme_box(fb, x + 1, y + 1, sw - 2, 18, EVA_PANEL);
    theme_box(fb, x + 1, y + 19, sw - 2, 1, EVA_DARK_AMBER);
    theme_text(fb, x + 4, y + 5, 34, 9, "SYNC", tint, THEME_LEFT);

    int sync_tenths = 984 + eva_sine((t_ms % 3200) * 360 / 3200, 6); /* 97.8%..99.0% */
    if (sync_tenths < 0) sync_tenths = 0;
    if (sync_tenths > 999) sync_tenths = 999;
    char sbuf[10];
    snprintf(sbuf, sizeof(sbuf), "%02d.%d%%", sync_tenths / 10, sync_tenths % 10);
    /* 3*8 + 2 + 7 + 4*2 = 41 px -> placed cleanly at x+58..x+108 */
    eva_draw_7seg_str(fb, x + 56, y + 3, 8, 13, 2, 2, sbuf, EVA_GREEN, EVA_GHOST_GRN);

    /* Subtle dark amber coordinate grid in lower waveform viewport (y+20..y+59) */
    for (int gx = 16; gx < sw - 2; gx += 16) {
        theme_box(fb, x + gx, y + 20, 1, sh - 22, EVA_GRID);
    }
    for (int gy = 29; gy < sh - 2; gy += 10) {
        theme_box(fb, x + 2, y + gy, sw - 4, 1, EVA_GRID);
    }

    /* Center zero-axis */
    int mid_y = y + 40;
    theme_box(fb, x + 3, mid_y, sw - 6, 1, EVA_DARK_AMBER);

    /* Breathing envelope + scrolling dual-harmonic curve (pure integer math) */
    int phase1 = (t_ms % 1800) * 360 / 1800;
    int phase2 = (t_ms % 1100) * 360 / 1100;
    int breath = 9 + (eva_sine((t_ms % 2600) * 360 / 2600, 4) + 4) / 2; /* 9..13 */
    int prev_y1 = mid_y;
    int prev_y2 = mid_y;
    int plot_w = sw - 8;

    for (int i = 0; i < plot_w; i += 2) {
        int a1 = i * 7 + phase1;
        int a2 = i * 13 - phase2;
        int dy1 = eva_sine(a1, breath) + eva_sine(a1 * 2 + phase2, 3);
        int dy2 = eva_sine(a2, breath - 3);

        if (dy1 > 16) dy1 = 16;
        if (dy1 < -16) dy1 = -16;
        if (dy2 > 15) dy2 = 15;
        if (dy2 < -15) dy2 = -15;

        int py1 = mid_y - dy1;
        int py2 = mid_y - dy2;
        int px = x + 4 + i;

        /* Secondary harmonic trace (amber / dim green) */
        if (i > 0) {
            int ylo = LV_MIN(prev_y2, py2);
            int yhi = LV_MAX(prev_y2, py2);
            theme_box(fb, px - 1, ylo, 1, yhi - ylo + 1, EVA_DIM_GREEN);
        }
        theme_box(fb, px, py2, 2, 1, tint);

        /* Primary sync curve (neon EVA-01 green) */
        if (i > 0) {
            int ylo = LV_MIN(prev_y1, py1);
            int yhi = LV_MAX(prev_y1, py1);
            theme_box(fb, px - 1, ylo, 2, yhi - ylo + 1, EVA_GREEN);
        }
        theme_box(fb, px, py1, 2, 2, EVA_GREEN);

        prev_y1 = py1;
        prev_y2 = py2;
    }
}

static void eva_art(pass_card_t *card, const olopinfo_params_t *params)
{
    const pass_profile_t *p = params->profile;
    fbdraw_fb_t *fb = &card->art;
    uint32_t tint = card->accent;
    uint32_t ink = eva_ink_on(tint);

    /* ---- TOP HUD (y = 0..56) ---- */
    /* Ultra-thin Ninebot-EVA electric-cyan & amber vertical edge light accents */
    theme_box(fb, 2, 8, 2, 41, EVA_CYAN);
    theme_box(fb, 356, 8, 2, 41, EVA_CYAN);

    /* Top-left NERV hazard stripe + EVA unit code badge + live 7-segment activity-limit bezel */
    eva_hazard_bar(fb, 8, 8, 222, 6, 12, tint, EVA_VOID);
    theme_box(fb, 8, 14, 222, 31, EVA_VOID);
    eva_frame_rect(fb, 8, 14, 222, 31, 1, EVA_GRID);
    theme_box(fb, 8, 14, 2, 31, EVA_CYAN);

    theme_box(fb, 12, 18, 75, 23, tint);
    theme_text(fb, 14, 21, 71, 15, p->code[0] ? p->code : "EVA-01", ink, THEME_CENTER);

    theme_disc(fb, 96, 30, 3, EVA_GREEN);
    eva_top_timer_bezel(fb, 108, 19, 0, tint);

    /* Bottom telemetry hairline under top-left HUD */
    theme_box(fb, 8, 47, 156, 2, EVA_CYAN);
    theme_box(fb, 168, 47, 62, 2, tint);

    /* Top-right: custom PASS_LOGO or iconic MAGI 3-core triad */
    card->has_logo = theme_image(fb, params, PASS_LOGO, 240, 8, 112, 40);
    if (!card->has_logo) {
        eva_magi_triad(fb, 244, 8, tint);
    }

    /* ---- BOTTOM TACTICAL PANEL (y = 464..640) ---- */
    /* Ultra-thin left & right electric-cyan / amber side glow strips */
    theme_box(fb, 2, 468, 2, 166, EVA_CYAN);
    theme_box(fb, 356, 468, 2, 166, tint);
    /* Top edge strip (y = 468..490): group (left) + role (right crimson alert block) */
    theme_box(fb, 8, 468, 196, 22, EVA_VOID);
    eva_frame_rect(fb, 8, 468, 196, 22, 1, tint);
    theme_box(fb, 8, 468, 5, 22, tint);
    theme_text(fb, 18, 472, 182, 13,
               p->group[0] ? p->group : "NERV // 3RD BRANCH", EVA_WHITE, THEME_LEFT);

    theme_box(fb, 208, 468, 144, 22, EVA_CRIMSON);
    theme_box(fb, 208, 468, 4, 22, EVA_WHITE);
    theme_text(fb, 215, 472, 133, 12,
               p->role[0] ? p->role : "FIRST CHILDREN", EVA_WHITE, THEME_CENTER);

    /* Main hard-edged industrial double frame (y = 492..624) */
    theme_box(fb, 8, 492, 344, 132, EVA_VOID);
    eva_frame_rect(fb, 8, 492, 344, 132, 1, tint);
    theme_box(fb, 11, 495, 338, 126, EVA_PANEL);
    eva_frame_rect(fb, 11, 495, 338, 126, 1, EVA_GRID);
    eva_corner_brackets(fb, 8, 492, 344, 132, 12, 2, tint);

    /* Left identity block: pilot/unit name + alias + 5-segment sync rating bar */
    theme_box(fb, 16, 500, 4, 46, tint);
    theme_text(fb, 25, p->alias[0] ? 499 : 507, 198, 29, p->name, EVA_WHITE, THEME_LEFT);
    if (p->alias[0]) {
        theme_text(fb, 25, 533, 198, 12, p->alias, tint, THEME_LEFT);
    }

    int rating = p->rating;
    if (rating < 0) rating = 0;
    if (rating > 5) rating = 5;
    for (int i = 0; i < 5; ++i) {
        uint32_t seg_col = EVA_GRID;
        if (i < rating) {
            seg_col = (i < 3) ? EVA_GREEN : tint;
        }
        theme_box(fb, 16 + i * 28, 551, 24, 7, seg_col);
    }
    theme_text(fb, 159, 549, 64, 11, "SYNC RATE", EVA_WHITE, THEME_LEFT);

    /* Right live oscilloscope window (initial t=0) */
    eva_scope_window(fb, 230, 499, 0, tint);

    /* Mid divider hairline */
    theme_box(fb, 16, 565, 328, 1, EVA_GRID);
    theme_box(fb, 16, 564, 52, 3, EVA_CRIMSON);
    theme_box(fb, 72, 564, 24, 3, tint);

    /* Lower specification row: tag badge + quote + detail + optional PASS_ICON */
    bool has_icon = theme_image(fb, params, PASS_ICON, 306, 574, 36, 36);
    int spec_right = has_icon ? 298 : 344;

    const char *tag_txt = p->tag[0] ? p->tag : "A.T. FIELD";
    theme_box(fb, 16, 571, 94, 17, tint);
    theme_text(fb, 19, 573, 88, 12, tag_txt, ink, THEME_CENTER);

    int qx = 116;
    int qw = spec_right - qx;
    if (qw > 24 && p->quote[0]) {
        theme_text(fb, qx, 572, qw, 13, p->quote, EVA_WHITE, THEME_LEFT);
    }

    int dw = spec_right - 16;
    if (p->detail[0]) {
        theme_text(fb, 16, 595, dw, 11, p->detail, EVA_WHITE, THEME_LEFT);
    } else if (p->quote[0] && qw <= 24) {
        theme_text(fb, 16, 595, dw, 11, p->quote, EVA_WHITE, THEME_LEFT);
    }

    /* Bottom NERV hazard finishing stripe (y = 626..636) */
    eva_hazard_bar(fb, 8, 626, 306, 10, 14, tint, EVA_VOID);
    theme_box(fb, 318, 626, 34, 10, EVA_CRIMSON);
}

/* Classic EVA CRT power-cut shutter exit: top/bottom collapse leaving a collapsing amber/white line. */
static void eva_crt_off(theme_frame_t *f, fbdraw_fb_t *fb)
{
    int shut = theme_ease(theme_phase(f->exit_ms, 20, 300));
    if (!shut) return;
    int cut = theme_scale(88, shut);
    theme_box(fb, 0, 0, 360, cut, 0);
    theme_box(fb, 0, 176 - cut, 360, cut, 0);

    int half = theme_scale(178, THEME_ONE - theme_ease(theme_phase(f->exit_ms, 280, 480)));
    if (half > 0) {
        theme_box(fb, 180 - half, cut, 2 * half, 1, EVA_WHITE);
        theme_box(fb, 180 - half, 175 - cut, 2 * half, 1, f->card->accent);
    }
}

static void eva_frame(theme_frame_t *f)
{
    int t = f->ms;
    int eject = theme_ease(theme_phase(f->exit_ms, 0, 260));
    uint32_t tint = f->card->accent;

    /* Top HUD region (360 x 56 = 20,160 px <= 66,000) */
    if (f->prev_ms < 780 || f->exit_ms >= 0) {
        fbdraw_fb_t *top = theme_region(f, 0, 0, 360, 56);
        int a = theme_ease(theme_phase(t, 0, 400));
        int b = theme_ease(theme_phase(t, 240, 720));
        theme_reveal(f, 0, 0, 234, 56, theme_scale(234, a - eject - THEME_ONE), 0);
        theme_reveal(f, 234, 0, 126, 56, theme_scale(126, THEME_ONE - b + eject), 0);
        /* Entry validation strobe on status LED + live 7-segment bezel once settled */
        if (!eject && t > 380 && t < 740) {
            theme_disc(top, 96, 30, 3, ((t / 70) % 2) ? EVA_CRIMSON : EVA_GREEN);
        }
        if (!eject && t >= 400) {
            eva_top_timer_bezel(top, 108, 19, t - 400, tint);
        }
        theme_present(f);
    }

    if (t < 220) return;

    /* Bottom main tactical panel (360 x 176 = 63,360 px <= 66,000) */
    fbdraw_fb_t *fb = theme_region(f, 0, 464, 360, 176);

    /* Top hazard group/role bar slides in from left & right */
    int grp = theme_ease(theme_phase(t, 220, 720));
    int role = theme_ease(theme_phase(t, 360, 840));
    theme_reveal(f, 0, 0, 206, 28, theme_scale(206, grp - THEME_ONE), 0);
    theme_reveal(f, 206, 0, 154, 28, theme_scale(154, THEME_ONE - role), 0);

    /* Main frame segmented shutter reveal + brief red/amber scanline strobe */
    int body = theme_ease(theme_phase(t, 520, 1240));
    if (body > 0) {
        int bands = 8;
        int band_h = 9; /* 8 * 9 = 72 px (local y = 28..100) */
        for (int i = 0; i < bands; ++i) {
            int bp = theme_ease(theme_phase(t, 520 + i * 55, 920 + i * 55));
            int dx = theme_scale(360, (i & 1) ? (THEME_ONE - bp) : (bp - THEME_ONE));
            theme_reveal(f, 0, 28 + i * band_h, 360, band_h, dx, 0);
        }
        if (f->exit_ms < 0 && t > 620 && t < 1260) {
            int scan_y = 28 + theme_scale(70, theme_phase(t, 620, 1260));
            theme_box(fb, 10, scan_y, 340, 2, ((t / 60) % 2) ? EVA_CRIMSON : tint);
        }
    }

    /* Live oscilloscope begins animating once body settles */
    if (f->exit_ms < 0 && t >= 1240) {
        eva_scope_window(fb, 230, 35, t - 1240, tint);
    }

    /* Lower spec strip & finishing NERV hazard bar */
    int spec = theme_ease(theme_phase(t, 980, 1680));
    int spec_w = theme_scale(360, spec);
    theme_reveal(f, 0, 100, spec_w, 60, 0, 0);
    if (f->exit_ms < 0 && spec > 0 && spec < THEME_ONE) {
        theme_box(fb, spec_w, 100, 3, 60, EVA_CRIMSON);
    }

    int foot = theme_ease(theme_phase(t, 1320, 1980));
    theme_reveal(f, 0, 160, 360, 16, theme_scale(360, THEME_ONE - foot), 0);

    eva_crt_off(f, fb);
    theme_present(f);
}

static void eva_idle(theme_frame_t *f)
{
    int t = f->idle_ms;

    /* Live status LED heartbeat + ticking 7-segment activity-limit bezel in top HUD (138 x 25 = 3,450 px) */
    fbdraw_fb_t *hud = theme_region(f, 90, 18, 138, 25);
    theme_reveal(f, 0, 0, 138, 25, 0, 0);
    int beat = eva_sine((t % 2000) * 360 / 2000, 100);
    theme_disc(hud, 6, 12, 3, beat > -30 ? EVA_GREEN : EVA_DIM_GREEN);
    eva_top_timer_bezel(hud, 18, 1, t, f->card->accent);
    theme_present(f);

    /* Continuous fluid dual-harmonic sync waveform + green 7-segment readout (114 x 61 = 6,954 px) */
    fbdraw_fb_t *scope = theme_region(f, 230, 499, 114, 61);
    eva_scope_window(scope, 0, 0, t, f->card->accent);
    theme_present(f);
}

static const uint32_t eva_palette[] = {
    EVA_VOID, EVA_PANEL, EVA_AMBER, EVA_CRIMSON, EVA_CYAN,
    EVA_GREEN, EVA_DIM_GREEN, EVA_WHITE, EVA_GRID, EVA_DARK_AMBER,
    EVA_GHOST_RED, EVA_GHOST_GRN,
};

const pass_design_t theme_eva = {
    .accent = EVA_AMBER,
    .colors = eva_palette,
    .color_count = (int)(sizeof(eva_palette) / sizeof(*eva_palette)),
    .prepare = eva_art,
    .draw = eva_frame,
    .idle = eva_idle,
};
