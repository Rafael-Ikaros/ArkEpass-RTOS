/*
 * FreeRTOS DEBE Layer 2 ARGB8888 UI plane backend for ArkEPass Next (drm_app_neo).
 *
 * Layer 2 uses per-pixel ARGB8888 alpha (DISP_FMT_ARGB8888, use_global_alpha=false)
 * so Next's semi-transparent glass panels float directly over Layer 0 live Cedrus video.
 * While menus are open (acquired), Layer 1 PRTS overlay is hidden so Pipe 1 renders
 * Layer 2 cleanly over Layer 0 without fighting Layer 1; releasing re-enables Layer 1.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "bsp_disp.h"
#include "bsp_pwm.h"
#include "config.h"
#include "overlay/overlay.h"
#include "render/mediaplayer.h"
#include "ui_host.h"
#include "ui_screens/ui_plane.h"

extern uint32_t     *ui_host_get_scanout_fb(void);
#ifndef EPASS_BIGSCREEN_LITE
extern overlay_t     g_overlay;
extern mediaplayer_t g_mediaplayer;
#endif

static int           s_layer = DRM_WARPPER_LAYER_UI;
static int           s_x_off = (int)DISP_SAFE_OFFSET_X;
static volatile bool s_acquired = false;
static bool          s_fade_active = false;

bool ui_plane_is_acquired(void)
{
    return s_acquired;
}

void ui_plane_rtos_bind(int debe_layer, int x_offset)
{
    s_layer = debe_layer;
    s_x_off = x_offset;
    bsp_disp_layer_enable(s_layer, false);
    bsp_disp_commit();
}

void ui_plane_device_bind(void *context)
{
    (void)context;
}

bool ui_plane_acquire(void)
{
    uint32_t *fb = ui_host_get_scanout_fb();
    if (!fb) {
        return false;
    }
    /* Cooperate with Next overlay engine so active opinfo/transitions pause cleanly
     * without fighting Layer 2, then hard-gate DEBE Layer 1 off while menus are open.
     * On high-res RGB565 panels (B0.1 800x1280), also disable Layer 0 while opaque UI
     * covers the screen to keep DDR1 DEBE scanout bandwidth well below saturation. */
#ifndef EPASS_BIGSCREEN_LITE
    (void)overlay_ui_acquire(&g_overlay);
#endif
    s_acquired = true;
    bsp_disp_layer_enable(DRM_WARPPER_LAYER_OVERLAY, false);
    if (ui_host_is_rgb565()) {
#ifndef EPASS_BIGSCREEN_LITE
        mediaplayer_set_background_covered(&g_mediaplayer, true);
#endif
        bsp_disp_video_enable(false);
    }
    ui_host_bind_ui_layer();
    bsp_disp_layer_enable(s_layer, true);
    bsp_disp_commit();
    return true;
}

bool ui_plane_release(void)
{
    s_acquired = false;
    bsp_disp_layer_enable(s_layer, false);
#ifndef EPASS_BIGSCREEN_LITE
    if (ui_host_is_rgb565()) {
        bsp_disp_video_enable(true);
        mediaplayer_set_background_covered(&g_mediaplayer, false);
    }
    bsp_disp_commit();
    (void)overlay_ui_release(&g_overlay);
#else
    bsp_disp_commit();
#endif
    return true;
}

void ui_plane_position(int x, int y, int alpha)
{
    if (!s_acquired) {
        return;
    }
    if (alpha <= 0) {
        bsp_disp_layer_enable(s_layer, false);
        bsp_disp_commit();
        return;
    }
    /* Keep use_global_alpha=false on ARGB8888 so A=0 pixels stay 100% transparent
     * over live video on suniv DEBE while sliding smoothly into place.
     * On >=640px full-width RGB565 panels (B0.1 800x1280), never set x != 0 because
     * x + panel_w > DEBE_DISSIZE overflows the suniv DEBE line DMA accumulator! */
    int pos_x = ui_host_is_rgb565() ? s_x_off : (s_x_off + x);
    int pos_y = ui_host_is_rgb565() ? 0 : y;
    if (!ui_host_is_rgb565()) {
        uint32_t *fb = ui_host_get_scanout_fb();
        uint32_t sw = DISP_SAFE_WIDTH, sh = DISP_SAFE_HEIGHT;
        bsp_disp_get_safe_size(&sw, &sh);
        bsp_disp_pin_debe_lastline_argb32(fb, sw, sh);
    }
    bsp_disp_layer_set_pos(s_layer, pos_x, pos_y);
    bsp_disp_layer_enable(s_layer, true);
    bsp_disp_commit();
}

bool ui_plane_hide_step(int x, int alpha)
{
    ui_plane_position(x, 0, alpha);
    (void)bsp_disp_wait_vsync(20U);
    return true;
}

bool ui_plane_palette(void)
{
    /* Direct 32-bit ARGB8888 needs no C8 palette upload */
    return true;
}

void ui_plane_dim(int amount)
{
    (void)amount;
}

void ui_plane_blackout(int held_dim, int amount)
{
    (void)held_dim;
    if (amount >= 250) {
        bsp_pwm0_set_backlight(0);
    }
}

void ui_plane_fade_black(int held_dim, void (*done)(void))
{
    (void)held_dim;
    s_fade_active = true;
    uint8_t cur_bl = bsp_pwm0_get_backlight();
    for (int step = 8; step >= 0; step--) {
        bsp_pwm0_set_backlight((uint8_t)((cur_bl * (uint32_t)step) / 8U));
        (void)bsp_disp_wait_vsync(25U);
    }
    s_fade_active = false;
    if (done) {
        done();
    }
}

bool ui_plane_fade_active(void)
{
    return s_fade_active;
}
