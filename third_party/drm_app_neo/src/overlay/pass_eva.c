#include "overlay/pass_theme.h"
#include <lvgl/lvgl.h>
#include <stdlib.h>

#define EVA_AMBER      0xffff7a00u
#define EVA_VOID       0xff0a0b0eu
#define EVA_PANEL      0xff14161du
#define EVA_CRIMSON    0xffe5192du
#define EVA_GREEN      0xff4af626u
#define EVA_DIM_GREEN  0xff1a5a12u
#define EVA_WHITE      0xfff4efe6u
#define EVA_GRID       0xff5a4836u
#define EVA_DARK_AMBER 0xff7a3a00u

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

/* Draw the iconic MAGI 3-core triad module (M1 / B2 / C3) when no custom logo is supplied. */
static void eva_magi_triad(fbdraw_fb_t *fb, int x, int y, uint32_t tint)
{
    theme_box(fb, x, y, 108, 40, EVA_VOID);
    eva_frame_rect(fb, x, y, 108, 40, 1, EVA_GRID);
    eva_corner_brackets(fb, x, y, 108, 40, 6, 1, tint);

    /* Inter-core bus traces */
    theme_box(fb, x + 53, y + 19, 2, 10, EVA_DARK_AMBER);
    theme_box(fb, x + 28, y + 25, 52, 1, EVA_DARK_AMBER);

    /* Top center core: B2 (BALTHASAR-2) */
    theme_box(fb, x + 36, y + 4, 36, 15, EVA_PANEL);
    eva_frame_rect(fb, x + 36, y + 4, 36, 15, 1, tint);
    theme_box(fb, x + 38, y + 6, 3, 11, EVA_GREEN);
    theme_text(fb, x + 42, y + 5, 28, 11, "B2", EVA_WHITE, THEME_CENTER);

    /* Bottom-left core: M1 (MELCHIOR-1) */
    theme_box(fb, x + 6, y + 22, 42, 14, EVA_PANEL);
    eva_frame_rect(fb, x + 6, y + 22, 42, 14, 1, tint);
    theme_box(fb, x + 8, y + 24, 3, 10, tint);
    theme_text(fb, x + 12, y + 23, 34, 11, "M1", EVA_WHITE, THEME_CENTER);

    /* Bottom-right core: C3 (CASPER-3) */
    theme_box(fb, x + 60, y + 22, 42, 14, EVA_PANEL);
    eva_frame_rect(fb, x + 60, y + 22, 42, 14, 1, EVA_CRIMSON);
    theme_box(fb, x + 62, y + 24, 3, 10, EVA_CRIMSON);
    theme_text(fb, x + 66, y + 23, 34, 11, "C3", EVA_WHITE, THEME_CENTER);
}

/* Draw real-time dual-harmonic A.T. Field / Sync Rate oscilloscope using integer lv_trigo_sin. */
static void eva_scope_window(fbdraw_fb_t *fb, int x, int y, int t_ms, uint32_t tint)
{
    const int sw = 114;
    const int sh = 61;

    theme_box(fb, x, y, sw, sh, EVA_VOID);
    eva_frame_rect(fb, x, y, sw, sh, 1, tint);

    /* Subtle dark amber coordinate grid */
    for (int gx = 16; gx < sw - 2; gx += 16) {
        theme_box(fb, x + gx, y + 12, 1, sh - 14, EVA_GRID);
    }
    for (int gy = 18; gy < sh - 2; gy += 12) {
        theme_box(fb, x + 2, y + gy, sw - 4, 1, EVA_GRID);
    }

    /* Scope header strip */
    theme_box(fb, x + 1, y + 1, sw - 2, 11, EVA_PANEL);
    theme_box(fb, x + 1, y + 12, sw - 2, 1, EVA_DARK_AMBER);
    theme_text(fb, x + 4, y + 1, 86, 9, "SYNC // WAVE", tint, THEME_LEFT);
    int pulse_phase = eva_sine((t_ms % 1200) * 360 / 1200, 100);
    theme_box(fb, x + sw - 9, y + 4, 5, 5, pulse_phase >= 0 ? EVA_GREEN : EVA_DIM_GREEN);

    /* Center zero-axis */
    int mid_y = y + 36;
    theme_box(fb, x + 3, mid_y, sw - 6, 1, EVA_DARK_AMBER);

    /* Breathing envelope + scrolling dual-harmonic curve (pure integer math) */
    int phase1 = (t_ms % 1800) * 360 / 1800;
    int phase2 = (t_ms % 1100) * 360 / 1100;
    int breath = 10 + (eva_sine((t_ms % 2600) * 360 / 2600, 4) + 4) / 2; /* 10..14 */
    int prev_y1 = mid_y;
    int prev_y2 = mid_y;
    int plot_w = sw - 8;

    for (int i = 0; i < plot_w; i += 2) {
        int a1 = i * 7 + phase1;
        int a2 = i * 13 - phase2;
        int dy1 = eva_sine(a1, breath) + eva_sine(a1 * 2 + phase2, 4);
        int dy2 = eva_sine(a2, breath - 3);

        if (dy1 > 19) dy1 = 19;
        if (dy1 < -19) dy1 = -19;
        if (dy2 > 18) dy2 = 18;
        if (dy2 < -18) dy2 = -18;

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
    /* Top-left NERV hazard stripe + EVA unit code badge + MAGI SYNC status */
    eva_hazard_bar(fb, 8, 8, 212, 8, 12, tint, EVA_VOID);
    theme_box(fb, 8, 16, 212, 29, EVA_VOID);
    eva_frame_rect(fb, 8, 16, 212, 29, 1, tint);

    theme_box(fb, 11, 19, 82, 23, tint);
    theme_text(fb, 13, 22, 78, 15, p->code[0] ? p->code : "EVA-01", ink, THEME_CENTER);

    theme_disc(fb, 105, 30, 4, EVA_GREEN);
    theme_text(fb, 115, 23, 101, 13, "MAGI // SYNC", EVA_WHITE, THEME_LEFT);

    /* Bottom telemetry hairline under top-left HUD */
    theme_box(fb, 8, 47, 150, 2, tint);
    theme_box(fb, 162, 47, 58, 2, EVA_CRIMSON);

    /* Top-right: custom PASS_LOGO or iconic MAGI 3-core triad */
    card->has_logo = theme_image(fb, params, PASS_LOGO, 240, 8, 112, 40);
    if (!card->has_logo) {
        eva_magi_triad(fb, 244, 8, tint);
    }

    /* ---- BOTTOM TACTICAL PANEL (y = 464..640) ---- */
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
        theme_reveal(f, 0, 0, 226, 56, theme_scale(226, a - eject - THEME_ONE), 0);
        theme_reveal(f, 226, 0, 134, 56, theme_scale(134, THEME_ONE - b + eject), 0);
        /* Entry validation strobe on status LED (alternating green/crimson) */
        if (!eject && t > 380 && t < 740) {
            theme_disc(top, 105, 30, 4, ((t / 70) % 2) ? EVA_CRIMSON : EVA_GREEN);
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

    /* Subtle green/dim-green sync LED heartbeat in top HUD */
    fbdraw_fb_t *led = theme_region(f, 100, 25, 11, 11);
    theme_reveal(f, 0, 0, 11, 11, 0, 0);
    int beat = eva_sine((t % 2000) * 360 / 2000, 100);
    theme_disc(led, 5, 5, 4, beat > -30 ? EVA_GREEN : EVA_DIM_GREEN);
    theme_present(f);

    /* Continuous fluid dual-harmonic sync waveform in right oscilloscope window */
    fbdraw_fb_t *scope = theme_region(f, 230, 499, 114, 61);
    eva_scope_window(scope, 0, 0, t, f->card->accent);
    theme_present(f);
}

static const uint32_t eva_palette[] = {
    EVA_VOID, EVA_PANEL, EVA_AMBER, EVA_CRIMSON,
    EVA_GREEN, EVA_DIM_GREEN, EVA_WHITE, EVA_GRID, EVA_DARK_AMBER,
};

const pass_design_t theme_eva = {
    .accent = EVA_AMBER,
    .colors = eva_palette,
    .color_count = (int)(sizeof(eva_palette) / sizeof(*eva_palette)),
    .prepare = eva_art,
    .draw = eva_frame,
    .idle = eva_idle,
};
