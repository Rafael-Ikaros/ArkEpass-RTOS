#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "FreeRTOS.h"
#include "task.h"

#include "apps/apps.h"
#include "boot_splash.h"
#include "bsp_disp.h"
#include "bsp_dma_pool.h"
#include "bsp_lradc.h"
#include "bsp_pwm.h"
#include "bsp_timer.h"
#include "config.h"
#include "driver/drm_warpper.h"
#include "key_rtos.h"
#include "lv_fs_epass.h"
#include "lvgl.h"
#include "mpy_app_host.h"
#include "operator_catalog.h"
#include "ota_updater.h"
#include "overlay/opinfo.h"
#include "overlay/overlay.h"
#include "power_gov.h"
#include "prts/operators.h"
#include "prts/prts.h"
#include "render/layer_animation.h"
#include "render/mediaplayer.h"
#include "soft_clock.h"
#include "syscfg.h"
#include "ui/font_registry.h"
#include "ui/ui_theme.h"
#include "epass_apps/epass_apps_rtos.h"
#include "next_ui/ui_status_bar_next.h"
#include "ui_host.h"
#include "ui_screens/screen_manager.h"
#include "ui_screens/ui_backend.h"
#include "ui_screens/ui_services.h"
#include "usb_service.h"
#include "utils/cacheassets.h"
#include "utils/respath.h"
#include "utils/settings.h"
#include "utils/timer.h"
#include "vfs_storage.h"
#include "wifi/wifi_sta.h"
#include "ff.h"

extern void ui_plane_rtos_bind(int debe_layer, int x_offset);
extern void filemanager_init(void *apps);

#define UI_DRAW_BUF_ROWS  48U

static uint32_t  s_ui_w = DISP_SAFE_WIDTH;
static uint32_t  s_ui_h = DISP_SAFE_HEIGHT;
static bool      s_ui_rgb565 = false; /* True on >=640px wide panels (B0.1 800x1280) to halve DDR1 scanout BW */
static size_t    s_ui_fb_bytes = DISP_SAFE_WIDTH * DISP_SAFE_HEIGHT * 4U;
static size_t    s_ui_draw_bytes = DISP_SAFE_WIDTH * UI_DRAW_BUF_ROWS * 4U;
static volatile bool s_handoff_promoted = false;
static volatile bool s_ota_trial_pending = false;
static volatile bool s_ota_confirm_done = false;
static uint64_t  s_ui_started_us = 0ULL;

static TaskHandle_t s_ui_task = NULL;
static volatile bool s_running = false;
static volatile uint32_t s_ui_heartbeat = 0U;
static volatile uint32_t s_lv_heartbeat = 0U;
static uint32_t *s_ui_scanout_fb = NULL;  /* Non-cacheable DMA pool (ARGB8888) */
static uint8_t  *s_draw_buf_1 = NULL;     /* Cacheable DDR1 draw buffer 1 */
static uint8_t  *s_draw_buf_2 = NULL;     /* Cacheable DDR1 draw buffer 2 */
static uint32_t  s_flush_count = 0;
static volatile bool s_boot_splash_active = false;
static volatile bool s_ui_landscape = false;
static bool          s_ui_portrait_split = false;

extern settings_t g_settings;
extern apps_t     g_apps;

/* Global media / overlay / PRTS singletons (referenced by prts.c) */
#ifndef EPASS_BIGSCREEN_LITE
drm_warpper_t      g_drm_warpper;
prts_timer_t       g_prts_timer;
layer_animation_t  g_layer_animation;
cacheassets_t      g_cacheassets;
mediaplayer_t      g_mediaplayer;
overlay_t          g_overlay;
prts_t             g_prts;
buffer_object_t    g_video_buf;
static uint8_t    *s_cache_assets_buf = NULL;
#endif

static volatile bool     s_usb_dirty_pending = false;
static volatile uint32_t s_usb_dirty_seq = 0U;
static volatile uint64_t s_usb_dirty_us = 0ULL;
#ifndef EPASS_BIGSCREEN_LITE
static int               s_deferred_op_switch = -1;
#endif

void epass_safe_reboot_quiesce(void)
{
#ifndef EPASS_BIGSCREEN_LITE
    mediaplayer_stop(&g_mediaplayer);
#endif
}

void ui_host_defer_operator_switch(int idx)
{
#ifndef EPASS_BIGSCREEN_LITE
    s_deferred_op_switch = idx;
#else
    (void)idx;
#endif
}

void epass_storage_will_modify_path(const char *fatfs_path)
{
#ifndef EPASS_BIGSCREEN_LITE
    if (!fatfs_path || !fatfs_path[0]) {
        return;
    }
    /* Push out any pending 2.5s USB-dirty catalog rescan so background PRTS reload
     * does not race to reopen files while host EPM/MTP is deleting or replacing them. */
    if (s_usb_dirty_pending) {
        s_usb_dirty_us = bsp_timer_get_us64();
        s_usb_dirty_seq++;
    }

    size_t plen = strlen(fatfs_path);
    while (plen > 0U && fatfs_path[plen - 1U] == '/') {
        plen--;
    }
    if (plen == 0U) return;

    bool matches_playing = false;
    if (g_mediaplayer.input_path[0]) {
        char playing[256];
        if (vfs_resolve_path(g_mediaplayer.input_path, playing, sizeof(playing))) {
            if (strncasecmp(playing, fatfs_path, plen) == 0 &&
                (playing[plen] == '\0' || playing[plen] == '/')) {
                matches_playing = true;
            }
        }
    }

    if (matches_playing) {
        printf("[vfs] stopping live playback before modifying %s\n", fatfs_path);
        mediaplayer_stop(&g_mediaplayer);
    }
#else
    (void)fatfs_path;
#endif
}

uint32_t *ui_host_get_scanout_fb(void)
{
    return s_ui_scanout_fb;
}

bool ui_host_is_rgb565(void)
{
    return s_ui_rgb565;
}

bool ui_host_is_boot_splash_active(void)
{
    return s_boot_splash_active;
}

size_t ui_host_get_fb_bytes(void)
{
    return s_ui_fb_bytes;
}

void ui_host_bind_ui_layer(void)
{
    if (!s_ui_scanout_fb) {
        return;
    }
    if (s_ui_portrait_split) {
        bsp_disp_layer_enable(DRM_WARPPER_LAYER_OVERLAY, false);
        s_ui_portrait_split = false;
    }
    uint32_t sw = DISP_SAFE_WIDTH, sh = DISP_SAFE_HEIGHT;
    bsp_disp_get_safe_size(&sw, &sh);
    disp_pixfmt_t fmt = s_ui_rgb565 ? DISP_FMT_RGB565 : DISP_FMT_ARGB8888;
    uint32_t pitch = sw * (s_ui_rgb565 ? 2U : 4U);
    if (!s_ui_rgb565) {
        bsp_disp_pin_debe_lastline_argb32(s_ui_scanout_fb, sw, sh);
    }
    bsp_disp_layer_config(DRM_WARPPER_LAYER_UI, 2, fmt,
                          bsp_disp_get_safe_offset_x(), 0U, sw, sh, pitch,
                          s_ui_scanout_fb, 255U, false);
}

void ui_host_set_landscape_ui_strip(uint32_t x_start, uint32_t width)
{
    if (!s_ui_scanout_fb) {
        return;
    }
    uint32_t sw = DISP_SAFE_WIDTH, sh = DISP_SAFE_HEIGHT;
    bsp_disp_get_safe_size(&sw, &sh);
    if (!s_ui_landscape || width == 0U || x_start >= sh || (x_start + width) > sh) {
        ui_host_bind_ui_layer();
        bsp_disp_layer_enable(DRM_WARPPER_LAYER_UI, true);
        bsp_disp_commit();
        return;
    }
    if (s_ui_portrait_split) {
        bsp_disp_layer_enable(DRM_WARPPER_LAYER_OVERLAY, false);
        s_ui_portrait_split = false;
    }
    disp_pixfmt_t fmt = s_ui_rgb565 ? DISP_FMT_RGB565 : DISP_FMT_ARGB8888;
    uint32_t pitch = sw * (s_ui_rgb565 ? 2U : 4U);
    const uint8_t *base = (const uint8_t *)s_ui_scanout_fb + (size_t)x_start * (size_t)pitch;
    bsp_disp_layer_config(DRM_WARPPER_LAYER_UI, 2, fmt,
                          bsp_disp_get_safe_offset_x(), x_start, sw, width, pitch,
                          base, 255U, false);
    bsp_disp_layer_enable(DRM_WARPPER_LAYER_UI, true);
    bsp_disp_commit();
}

void ui_host_set_landscape_top_overlay(uint32_t bar_h, uint8_t alpha)
{
    if (!s_ui_scanout_fb) {
        return;
    }
    uint32_t sw = DISP_SAFE_WIDTH, sh = DISP_SAFE_HEIGHT;
    bsp_disp_get_safe_size(&sw, &sh);
    if (!s_ui_landscape || bar_h == 0U || bar_h >= sw) {
        ui_host_bind_ui_layer();
        bsp_disp_layer_enable(DRM_WARPPER_LAYER_UI, true);
        bsp_disp_commit();
        return;
    }
    if (s_ui_portrait_split) {
        bsp_disp_layer_enable(DRM_WARPPER_LAYER_OVERLAY, false);
        s_ui_portrait_split = false;
    }
    /* 90 deg CW landscape mapping: logical top strip y in [0..bar_h-1], x in [0..sh-1]
     * maps to physical columns px in [sw-bar_h..sw-1], rows py in [0..sh-1].
     * DEBE Layer 2 scans only bar_h pixels per line (~10% DDR1 bandwidth vs full screen). */
    disp_pixfmt_t fmt = s_ui_rgb565 ? DISP_FMT_RGB565 : DISP_FMT_ARGB8888;
    uint32_t bpp = s_ui_rgb565 ? 2U : 4U;
    uint32_t pitch = sw * bpp;
    uint32_t px_start = sw - bar_h;
    const uint8_t *base = (const uint8_t *)s_ui_scanout_fb + (size_t)px_start * (size_t)bpp;
    bool use_ga = s_ui_rgb565 && (alpha < 255U);
    bsp_disp_layer_config(DRM_WARPPER_LAYER_UI, 2, fmt,
                          bsp_disp_get_safe_offset_x() + px_start, 0U, bar_h, sh, pitch,
                          base, use_ga ? alpha : 255U, use_ga);
    bsp_disp_layer_enable(DRM_WARPPER_LAYER_UI, true);
    bsp_disp_commit();
}

void ui_host_set_portrait_video_cutout(uint32_t y_start, uint32_t height)
{
    if (!s_ui_scanout_fb) {
        return;
    }
    uint32_t sw = DISP_SAFE_WIDTH, sh = DISP_SAFE_HEIGHT;
    bsp_disp_get_safe_size(&sw, &sh);
    if (s_ui_landscape || height == 0U || y_start >= sh || (y_start + height) > sh) {
        ui_host_bind_ui_layer();
        bsp_disp_layer_enable(DRM_WARPPER_LAYER_UI, true);
        bsp_disp_commit();
        return;
    }
    /* Split portrait UI across DEBE Layer 2 (top: y=[0..y_start-1]) and
     * DEBE Layer 1 (bottom: y=[y_start+height..sh-1]) reading from the same
     * s_ui_scanout_fb, leaving y=[y_start..y_start+height-1] exclusively for
     * DEFE Layer 0 with zero pixel overlap and zero extra framebuffer DMA. */
    disp_pixfmt_t fmt = s_ui_rgb565 ? DISP_FMT_RGB565 : DISP_FMT_ARGB8888;
    uint32_t bpp = s_ui_rgb565 ? 2U : 4U;
    uint32_t pitch = sw * bpp;
    uint32_t safe_x = bsp_disp_get_safe_offset_x();
    uint32_t top_h = y_start;
    uint32_t bot_y = y_start + height;
    uint32_t bot_h = sh - bot_y;

    if (top_h > 0U) {
        bsp_disp_layer_config(DRM_WARPPER_LAYER_UI, 2, fmt,
                              safe_x, 0U, sw, top_h, pitch,
                              s_ui_scanout_fb, 255U, false);
        bsp_disp_layer_enable(DRM_WARPPER_LAYER_UI, true);
    } else {
        bsp_disp_layer_enable(DRM_WARPPER_LAYER_UI, false);
    }

    if (bot_h > 0U) {
        const uint8_t *bot_base = (const uint8_t *)s_ui_scanout_fb + (size_t)bot_y * (size_t)pitch;
        bsp_disp_layer_config(DRM_WARPPER_LAYER_OVERLAY, 1, fmt,
                              safe_x, bot_y, sw, bot_h, pitch,
                              bot_base, 255U, false);
        bsp_disp_layer_enable(DRM_WARPPER_LAYER_OVERLAY, true);
        s_ui_portrait_split = true;
    } else {
        bsp_disp_layer_enable(DRM_WARPPER_LAYER_OVERLAY, false);
        s_ui_portrait_split = false;
    }
    bsp_disp_commit();
}

int ui_host_get_scale(void)
{
    return (s_ui_w >= 640U) ? 2 : 1;
}

bool ui_host_is_landscape(void)
{
    return s_ui_landscape;
}

void ui_host_set_landscape(bool landscape)
{
    if (s_ui_landscape == landscape) {
        return;
    }
    s_ui_landscape = landscape;
    if (s_ui_scanout_fb) {
        memset(s_ui_scanout_fb, 0, s_ui_fb_bytes);
        if (!landscape || s_ui_portrait_split) {
            ui_host_bind_ui_layer();
            bsp_disp_layer_enable(DRM_WARPPER_LAYER_UI, true);
            bsp_disp_commit();
        }
    }
    lv_display_t *disp = lv_display_get_default();
    if (disp) {
        if (landscape) {
            lv_display_set_resolution(disp, (int32_t)s_ui_h, (int32_t)s_ui_w);
        } else {
            lv_display_set_resolution(disp, (int32_t)s_ui_w, (int32_t)s_ui_h);
        }
    }
}

static void on_usb_storage_dirty(void)
{
    s_usb_dirty_us = bsp_timer_get_us64();
    s_usb_dirty_seq++;
    s_usb_dirty_pending = true;
}

/* Request heap-safe PRTS catalog reload via Next prts_tick_thread */
int ui_host_reload_catalog(bool use_sd)
{
    (void)use_sd;
#ifndef EPASS_BIGSCREEN_LITE
    prts_request_reload_assets(&g_prts);
#endif
    return 0;
}

void mount_video_layer_callback(void *userdata, bool is_last)
{
    (void)userdata;
    (void)is_last;
#ifndef EPASS_BIGSCREEN_LITE
    if (g_video_buf.vaddr) {
        drm_warpper_mount_layer(&g_drm_warpper, DRM_WARPPER_LAYER_VIDEO, 0, 0, &g_video_buf);
    }
    drm_warpper_set_layer_coord(&g_drm_warpper, DRM_WARPPER_LAYER_OVERLAY, 0, 0);
#endif
}

void ui_host_release_bg_dma(void)
{
#ifndef EPASS_BIGSCREEN_LITE
    /* Ensure PRTS overlay worker & animations are idle and DEBE/DEFE stopped scanning
     * before freeing Layer 1 (900 KiB) + Layer 0 park buffer (360 KiB) + DEFE scratch. */
    overlay_abort(&g_overlay);
    layer_animation_invalidate(&g_layer_animation, DRM_WARPPER_LAYER_OVERLAY);
    (void)drm_warpper_flush_layer(&g_drm_warpper, DRM_WARPPER_LAYER_OVERLAY);

    bsp_disp_layer_enable(DRM_WARPPER_LAYER_OVERLAY, false);
    bsp_disp_video_enable(false);
    bsp_disp_commit();
    (void)bsp_disp_wait_vsync(25U);

    pthread_mutex_lock(&g_overlay.foreground_lock);
    if (g_overlay.overlay_buf.vaddr) {
        drm_warpper_free_buffer(&g_drm_warpper, DRM_WARPPER_LAYER_OVERLAY, &g_overlay.overlay_buf);
    }
    pthread_mutex_unlock(&g_overlay.foreground_lock);

    if (g_video_buf.vaddr) {
        drm_warpper_free_buffer(&g_drm_warpper, DRM_WARPPER_LAYER_VIDEO, &g_video_buf);
    }
    bsp_disp_video_release_scratch();

    printf("[dma] released bg overlay/video DMA (used=%u/%u KiB)\n",
           (unsigned)(bsp_dma_pool_used() / 1024U),
           (unsigned)(bsp_dma_pool_total() / 1024U));
#endif
}

void ui_host_restore_bg_dma(void)
{
    /* Reclaim any foreground app DEFE yflip scratch before rebuilding bg buffers */
    bsp_disp_video_release_scratch();
#ifndef EPASS_BIGSCREEN_LITE
    if (!g_video_buf.vaddr &&
        drm_warpper_allocate_buffer(&g_drm_warpper, DRM_WARPPER_LAYER_VIDEO, &g_video_buf) == 0) {
        uint32_t aw = (VIDEO_WIDTH + 31U) & ~31U;
        uint32_t ah = (VIDEO_HEIGHT + 31U) & ~31U;
        bsp_disp_fill_tiled_nv12_black(g_video_buf.vaddr, aw, aw * ah, g_video_buf.size);
        drm_warpper_mount_layer(&g_drm_warpper, DRM_WARPPER_LAYER_VIDEO, 0, 0, &g_video_buf);
    }

    pthread_mutex_lock(&g_overlay.foreground_lock);
    if (!g_overlay.overlay_buf.vaddr &&
        drm_warpper_allocate_buffer(&g_drm_warpper, DRM_WARPPER_LAYER_OVERLAY, &g_overlay.overlay_buf) == 0) {
        memset(g_overlay.overlay_buf.vaddr, 0, OVERLAY_BUF_BYTES);
        drm_warpper_mount_layer(&g_drm_warpper, DRM_WARPPER_LAYER_OVERLAY,
                                OVERLAY_WIDTH, 0, &g_overlay.overlay_buf);
    }
    pthread_mutex_unlock(&g_overlay.foreground_lock);

    printf("[dma] restored bg overlay/video DMA (used=%u/%u KiB)\n",
           (unsigned)(bsp_dma_pool_used() / 1024U),
           (unsigned)(bsp_dma_pool_total() / 1024U));
#endif
}

static uint32_t lv_tick_cb(void)
{
    s_lv_heartbeat++;
    return (uint32_t)(bsp_timer_get_us64() / 1000ULL);
}

static void disp_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    if (s_boot_splash_active || !s_ui_scanout_fb || !area || !px_map) {
        lv_display_flush_ready(disp);
        return;
    }

    if (!s_ui_landscape) {
        int32_t x1 = area->x1 < 0 ? 0 : area->x1;
        int32_t y1 = area->y1 < 0 ? 0 : area->y1;
        int32_t x2 = area->x2 >= (int32_t)s_ui_w ? ((int32_t)s_ui_w - 1) : area->x2;
        int32_t y2 = area->y2 >= (int32_t)s_ui_h ? ((int32_t)s_ui_h - 1) : area->y2;

        if (x1 <= x2 && y1 <= y2) {
            uint32_t copy_px = (uint32_t)(x2 - x1 + 1);
            uint32_t src_stride_px = (uint32_t)(area->x2 - area->x1 + 1);
            if (s_ui_rgb565) {
                const uint16_t *src = (const uint16_t *)px_map;
                uint16_t *fb16 = (uint16_t *)s_ui_scanout_fb;
                src += (uint32_t)(y1 - area->y1) * src_stride_px + (uint32_t)(x1 - area->x1);
                for (int32_t y = y1; y <= y2; y++) {
                    uint16_t *dst = fb16 + ((uint32_t)y * s_ui_w) + (uint32_t)x1;
                    memcpy(dst, src, copy_px * 2U);
                    src += src_stride_px;
                }
            } else {
                const uint32_t *src = (const uint32_t *)px_map;
                src += (uint32_t)(y1 - area->y1) * src_stride_px + (uint32_t)(x1 - area->x1);
                for (int32_t y = y1; y <= y2; y++) {
                    uint32_t *dst = s_ui_scanout_fb + ((uint32_t)y * s_ui_w) + (uint32_t)x1;
                    memcpy(dst, src, copy_px * 4U);
                    src += src_stride_px;
                }
                bsp_disp_pin_debe_lastline_argb32(s_ui_scanout_fb, s_ui_w, s_ui_h);
            }
            s_flush_count++;
        }
    } else {
        /* 90 deg CW landscape mapping: logical (s_ui_h x s_ui_w) -> physical (s_ui_w x s_ui_h) */
        int32_t x1 = area->x1 < 0 ? 0 : area->x1;
        int32_t y1 = area->y1 < 0 ? 0 : area->y1;
        int32_t x2 = area->x2 >= (int32_t)s_ui_h ? ((int32_t)s_ui_h - 1) : area->x2;
        int32_t y2 = area->y2 >= (int32_t)s_ui_w ? ((int32_t)s_ui_w - 1) : area->y2;

        if (x1 <= x2 && y1 <= y2) {
            uint32_t src_stride_px = (uint32_t)(area->x2 - area->x1 + 1);
            if (s_ui_rgb565) {
                const uint16_t *src = (const uint16_t *)px_map;
                uint16_t *fb16 = (uint16_t *)s_ui_scanout_fb;
                src += (uint32_t)(y1 - area->y1) * src_stride_px + (uint32_t)(x1 - area->x1);
                for (int32_t y = y1; y <= y2; y++) {
                    uint32_t px = (s_ui_w - 1U) - (uint32_t)y;
                    uint16_t *dst_col = fb16 + ((uint32_t)x1 * s_ui_w) + px;
                    const uint16_t *srow = src;
                    for (int32_t x = x1; x <= x2; x++) {
                        *dst_col = *srow++;
                        dst_col += s_ui_w;
                    }
                    src += src_stride_px;
                }
            } else {
                const uint32_t *src = (const uint32_t *)px_map;
                src += (uint32_t)(y1 - area->y1) * src_stride_px + (uint32_t)(x1 - area->x1);
                for (int32_t y = y1; y <= y2; y++) {
                    uint32_t px = (s_ui_w - 1U) - (uint32_t)y;
                    uint32_t *dst_col = s_ui_scanout_fb + ((uint32_t)x1 * s_ui_w) + px;
                    const uint32_t *srow = src;
                    for (int32_t x = x1; x <= x2; x++) {
                        *dst_col = *srow++;
                        dst_col += s_ui_w;
                    }
                    src += src_stride_px;
                }
                bsp_disp_pin_debe_lastline_argb32(s_ui_scanout_fb, s_ui_w, s_ui_h);
            }
            s_flush_count++;
        }
    }

    lv_display_flush_ready(disp);
}

static void ui_task_entry(void *arg)
{
    (void)arg;
    syscfg_data_t *cfg = vfs_get_syscfg();
    uint32_t rev   = cfg ? cfg->board_rev : EPASS_BOARD_REV_0_5;
    uint32_t scr   = cfg ? cfg->screen_type : EPASS_SCREEN_LAOWU;
    bool swap_br   = cfg ? (cfg->swap_br != 0U) : (syscfg_default_swap_br(scr) != 0U);
    int brightness = cfg ? cfg->brightness : 6;
    uint8_t boot_style = cfg ? cfg->boot_style : 0U;

    /* Auto-detect ArkEPass B0.1 (SSD2828 chip ID 0x2828) on first unconfigured boot */
    if (cfg && !cfg->hw_configured &&
#ifdef EPASS_BIGSCREEN_LITE
        true
#else
        bsp_disp_probe_ssd2828()
#endif
    ) {
        printf("[disp] Auto-detected ArkEPass B0.1 (SSD2828 0x2828, 800x1280 LCD10)\n");
        rev = EPASS_BOARD_REV_B0_1;
        scr = EPASS_SCREEN_LCD10_SSD2828;
        cfg->board_rev = rev;
        cfg->screen_type = scr;
        cfg->swap_br = syscfg_default_swap_br(scr);
        swap_br = (cfg->swap_br != 0U);
        cfg->usb_mode = 5U; /* Default to USB_SVC_MODE_EPASS (EPM) across all devices */
        cfg->migration_flags |= SYSCFG_MIG_B01_DEFAULT_EPM;
        cfg->hw_configured = 1U;
        cfg->onboarding_done = 1U;
        (void)vfs_save_syscfg();
    } else if (cfg && cfg->hw_configured && syscfg_migrate_b01_default_epm(cfg)) {
        printf("[disp] Migrated legacy B0.1 syscfg default USB mode -> %lu (EPM flag set)\n",
               (unsigned long)cfg->usb_mode);
        (void)vfs_save_syscfg();
    }

    bsp_pwm0_init();
    bsp_lradc_init();
    bsp_gpadc_init_for_board(rev);
    bsp_disp_init(rev, scr, swap_br);

    bsp_disp_get_safe_size(&s_ui_w, &s_ui_h);
    s_ui_rgb565 = (s_ui_w >= 640U);
    uint32_t ui_bpp = s_ui_rgb565 ? 2U : 4U;
    s_ui_fb_bytes = (size_t)s_ui_w * (size_t)s_ui_h * ui_bpp;
    s_ui_draw_bytes = (size_t)s_ui_w * UI_DRAW_BUF_ROWS * ui_bpp;

    s_ui_scanout_fb = (uint32_t *)bsp_dma_pool_alloc(s_ui_fb_bytes, 4096U);
    s_draw_buf_1 = (uint8_t *)malloc(s_ui_draw_bytes);
    s_draw_buf_2 = (uint8_t *)malloc(s_ui_draw_bytes);

    if (!s_ui_scanout_fb || !s_draw_buf_1 || !s_draw_buf_2) {
        printf("[ui] buffer alloc failed (%ux%u)\n", (unsigned)s_ui_w, (unsigned)s_ui_h);
        vTaskDelete(NULL);
        return;
    }

    memset(s_ui_scanout_fb, 0, s_ui_fb_bytes);

    /* Present chosen boot style (0 = Clean Logo, 1 = srgnboot BIOS + progress bar) on Layer 2 RGB565 */
    uint16_t *splash_fb = (uint16_t *)s_ui_scanout_fb;
    s_boot_splash_active = true;
    bsp_disp_layer_config(DRM_WARPPER_LAYER_UI, 2, DISP_FMT_RGB565,
                          bsp_disp_get_safe_offset_x(), 0U, s_ui_w, s_ui_h, s_ui_w * 2U,
                          splash_fb, 255, false);
    bsp_disp_layer_enable(DRM_WARPPER_LAYER_UI, true);
    bsp_disp_commit();
    (void)boot_splash_show_logo_styled(splash_fb, s_ui_w, s_ui_h,
                                       boot_style, 1U, "Display & DEBE Ready");
    bsp_pwm0_set_brightness_level(brightness);

    /* Init DRM/DEBE wrapper + animation/timer + video park buffer + cacheassets + overlay */
    respath_init();
    (void)f_mkdir("1:/.epass");
#ifndef EPASS_BIGSCREEN_LITE
    drm_warpper_init(&g_drm_warpper);
    prts_timer_init(&g_prts_timer);
    layer_animation_init(&g_layer_animation, &g_drm_warpper);

    drm_warpper_init_layer(&g_drm_warpper, DRM_WARPPER_LAYER_VIDEO,
                           VIDEO_WIDTH, VIDEO_HEIGHT, DRM_WARPPER_LAYER_MODE_MB32_NV12);
    if (drm_warpper_allocate_buffer(&g_drm_warpper, DRM_WARPPER_LAYER_VIDEO, &g_video_buf) == 0) {
        uint32_t aw = (VIDEO_WIDTH + 31U) & ~31U;
        uint32_t ah = (VIDEO_HEIGHT + 31U) & ~31U;
        bsp_disp_fill_tiled_nv12_black(g_video_buf.vaddr, aw, aw * ah, g_video_buf.size);
        drm_warpper_mount_layer(&g_drm_warpper, DRM_WARPPER_LAYER_VIDEO, 0, 0, &g_video_buf);
    }
    mediaplayer_init(&g_mediaplayer, &g_drm_warpper);

    s_cache_assets_buf = (uint8_t *)malloc(CACHED_ASSETS_MAX_SIZE);
    if (s_cache_assets_buf) {
        cacheassets_init(&g_cacheassets, s_cache_assets_buf, CACHED_ASSETS_MAX_SIZE);
        cacheassets_put_asset(&g_cacheassets, CACHE_ASSETS_AK_BAR, (char *)respath(CACHED_ASSETS_FILE_AK_BAR));
        cacheassets_put_asset(&g_cacheassets, CACHE_ASSETS_BTM_LEFT_BAR, (char *)respath(CACHED_ASSETS_FILE_BTM_LEFT_BAR));
        cacheassets_put_asset(&g_cacheassets, CACHE_ASSETS_TOP_LEFT_RECT, (char *)respath(CACHED_ASSETS_FILE_TOP_LEFT_RECT));
        cacheassets_put_asset(&g_cacheassets, CACHE_ASSETS_TOP_LEFT_RHODES, (char *)respath(CACHED_ASSETS_FILE_TOP_LEFT_RHODES));
        cacheassets_put_asset(&g_cacheassets, CACHE_ASSETS_TOP_RIGHT_BAR, (char *)respath(CACHED_ASSETS_FILE_TOP_RIGHT_BAR));
        cacheassets_put_asset(&g_cacheassets, CACHE_ASSETS_TOP_RIGHT_ARROW, (char *)respath(CACHED_ASSETS_FILE_TOP_RIGHT_ARROW));
    }

    if (boot_style == 1U) {
        boot_splash_update_progress(splash_fb, s_ui_w, s_ui_h, 2U, "Media & Assets");
    }

    drm_warpper_init_layer(&g_drm_warpper, DRM_WARPPER_LAYER_OVERLAY,
                           UI_WIDTH, UI_HEIGHT, DRM_WARPPER_LAYER_MODE_ARGB8888);
    overlay_init(&g_overlay, &g_drm_warpper, &g_layer_animation);

    drm_warpper_init_layer(&g_drm_warpper, DRM_WARPPER_LAYER_UI,
                           s_ui_w, s_ui_h, DRM_WARPPER_LAYER_MODE_ARGB8888);
#else
    if (boot_style == 1U) {
        boot_splash_update_progress(splash_fb, s_ui_w, s_ui_h, 2U, "BigScreen Lite");
    }
#endif

    lv_init();
    lv_tick_set_cb(lv_tick_cb);
    lv_fs_epass_init();

    lv_display_t *disp = lv_display_create((int32_t)s_ui_w, (int32_t)s_ui_h);
    lv_display_set_color_format(disp, s_ui_rgb565 ? LV_COLOR_FORMAT_RGB565 : LV_COLOR_FORMAT_ARGB8888);
    lv_display_set_buffers(disp, s_draw_buf_1, s_draw_buf_2, (uint32_t)s_ui_draw_bytes,
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(disp, disp_flush_cb);

    settings_init(&g_settings);
    font_registry_init();
#ifndef EPASS_BIGSCREEN_LITE
    bool pending_ota_ceremony =
        (cfg != NULL &&
         cfg->hw_configured == 1U &&
         cfg->onboarding_done == 1U &&
         cfg->boot_app == EPASS_BOOT_APP_NONE &&
         (cfg->migration_flags & SYSCFG_MIG_V150_CEREMONY) == 0U);
#endif
    ui_theme_refresh_list();
    (void)ui_theme_apply_by_id(syscfg_get_active_theme(cfg));
    ui_services_init();
    filemanager_init(&g_apps);

    screens_init();
    key_rtos_init();
    lv_indev_set_group(key_rtos_get_indev(), screens_group());
    ui_status_bar_next_init();

    if (boot_style == 1U) {
        boot_splash_update_progress(splash_fb, s_ui_w, s_ui_h, 3U,
#ifdef EPASS_BIGSCREEN_LITE
                                    "LVGL & Apps"
#else
                                    "LVGL & PRTS"
#endif
        );
    }

    soft_clock_init(cfg ? cfg->tz_offset_hours : 8);
#ifndef EPASS_BIGSCREEN_LITE
    /* Pre-warm Arknights overlay display/body fonts on the main UI thread before PRTS
     * spawns background threads, eliminating concurrent lv_freetype_font_create() races. */
    {
        static const int prewarm_display_px[] = { 40, 36, 32, 28, 24, 22, 20, 18, 16, 14 };
        for (size_t i = 0; i < sizeof(prewarm_display_px) / sizeof(prewarm_display_px[0]); i++) {
            (void)font_get(FONT_DISPLAY, prewarm_display_px[i]);
        }
        (void)font_get(FONT_BODY, 14);
    }
    prts_init(&g_prts, &g_overlay);
    (void)prts_ui_ready(&g_prts);
    (void)operator_catalog_save_cache();
    ui_backend_init(&g_prts, &g_apps);
#else
    ui_backend_init(NULL, &g_apps);
#endif
    mpy_app_host_init();

    uint32_t init_usb_raw = cfg ? cfg->usb_mode : (uint32_t)USB_SVC_MODE_EPASS;
    usb_svc_mode_t init_usb = (init_usb_raw <= (uint32_t)USB_SVC_MODE_EPASS)
        ? (usb_svc_mode_t)init_usb_raw : USB_SVC_MODE_EPASS;
    usb_service_init(init_usb, on_usb_storage_dirty);

#ifndef EPASS_BIGSCREEN_LITE
    if (pending_ota_ceremony) {
        bsp_disp_video_enable(false);
        bsp_disp_commit();
    }
#endif

    /* Play custom user boot animation only if placed in boot-animation/; otherwise keep
     * boot splash visible until ready, then hand off cleanly to LVGL UI. */
    if (!boot_splash_play_animation(splash_fb, s_ui_w, s_ui_h, 2U)) {
        if (boot_style == 1U) {
            boot_splash_update_progress(splash_fb, s_ui_w, s_ui_h, 4U,
#ifdef EPASS_BIGSCREEN_LITE
                                        "Ready"
#else
                                        "Video Ready"
#endif
            );
        }
#ifndef EPASS_BIGSCREEN_LITE
        if (!pending_ota_ceremony) {
            for (uint32_t wait_i = 0; wait_i < 60U; wait_i++) {
                if (drm_warpper_is_prts_first_content_ready(&g_drm_warpper) ||
                    drm_warpper_is_startup_fallback_first_frame_visible(&g_drm_warpper)) {
                    break;
                }
                vTaskDelay(pdMS_TO_TICKS(10));
            }
        }
#endif
        if (s_ui_rgb565) {
            vTaskDelay(pdMS_TO_TICKS(200));
            bsp_disp_layer_enable(DRM_WARPPER_LAYER_UI, false);
            bsp_disp_commit();
            (void)bsp_disp_wait_vsync(25U);
            s_boot_splash_active = false;
#ifndef EPASS_BIGSCREEN_LITE
            if (!pending_ota_ceremony) {
                bsp_disp_video_enable(true);
            }
#endif
        } else {
            boot_splash_alpha_fade_out(DRM_WARPPER_LAYER_UI, 18U);
        }
    }

    /* Switch Layer 2 cleanly to Next UI format (RGB565 on >=640px panels, ARGB8888 on 360px) */
    (void)bsp_disp_wait_vsync(25U);
    memset(s_ui_scanout_fb, 0, s_ui_fb_bytes);
    ui_host_bind_ui_layer();
    ui_plane_rtos_bind(DRM_WARPPER_LAYER_UI, (int)bsp_disp_get_safe_offset_x());
    s_boot_splash_active = false;
#ifndef EPASS_BIGSCREEN_LITE
    if (s_ui_rgb565 && !pending_ota_ceremony) {
        bsp_disp_video_enable(true);
    }
#endif
    lv_obj_invalidate(lv_screen_active());

    /* Scan installed dynamic .epapp packages before building Next UI screens */
    (void)epass_apps_rescan();

#ifdef EPASS_BIGSCREEN_LITE
    /* Big-screen lite firmware has no background PRTS video -> go straight to Main Menu */
    screen_show(SCREEN_MAINMENU);
#else
    /* Start on SCREEN_SPINNER so live 60 FPS video + PRTS overlay take center stage */
    screen_show(SCREEN_SPINNER);
    drm_warpper_mark_gui_ready(&g_drm_warpper);
#endif

    /* Non-blocking background auto-connect for saved XR819 Wi-Fi credentials */
    wifi_sta_start_auto_connect_task();

    /* Arm UI running flag & OTA trial health confirmation BEFORE any blocking one-time ceremony
     * so heartbeat_task can confirm the A/B slot after 5s even while the 9.6s ceremony plays. */
    s_ui_started_us = bsp_timer_get_us64();
    s_handoff_promoted = false;
    s_ota_trial_pending = ota_needs_confirm();
    s_ota_confirm_done = !s_ota_trial_pending;
    s_running = true;

#ifndef EPASS_BIGSCREEN_LITE
    if (pending_ota_ceremony) {
        extern void epass_play_theme_launch_anim_by_id(const char *theme_id);
        const char *active_tid = syscfg_get_active_theme(cfg);
        cfg->migration_flags |= SYSCFG_MIG_V150_CEREMONY;
        cfg->first_boot_anim_done = 1U;
        (void)vfs_save_syscfg();
        printf("[ui] OTA upgrade one-time startup ceremony (theme=%s)\n", active_tid);
        epass_play_theme_launch_anim_by_id(active_tid);
    }
#endif

    /* Boot orchestration:
     *  - hw_configured == 0 -> launch universal hardware & screen selection wizard
     *  - onboarding_done == 0 (full build only) -> launch 7-page quick_start tutorial
     *  - boot_app != none   -> auto-launch configured default app (bambu_panel / usb_cast) */
    bool boot_auto_queued = false;
    if (cfg && cfg->hw_configured == 0U) {
        printf("[ui] universal first boot (hw_configured=0) -> launching hardware/screen wizard\n");
        (void)epass_apps_request_launch(EPASS_APP_FIRSTBOOT_HW, NULL);
    }
#ifndef EPASS_BIGSCREEN_LITE
    else if (cfg && cfg->onboarding_done == 0U) {
        extern void quick_start_set_first_boot_mode(bool is_first_boot);
        printf("[ui] first boot onboarding (onboarding_done=0) -> launching quick_start tutorial\n");
        boot_auto_queued = true;
        quick_start_set_first_boot_mode(true);
        (void)epass_apps_request_launch(EPASS_APP_QUICK_START, NULL);
    }
#endif
    else if (cfg && cfg->boot_app != EPASS_BOOT_APP_NONE) {
        const char *bslug = syscfg_boot_app_name(cfg->boot_app);
        epass_app_id_t bid = epass_apps_find_by_slug(bslug);
        if (bid != EPASS_APP_NONE) {
            printf("[ui] boot_app='%s' -> auto-launching\n", bslug);
            boot_auto_queued = true;
            (void)epass_apps_request_launch(bid, NULL);
        } else {
            printf("[ui] boot_app='%s' not available, staying on menu\n", bslug);
        }
    }

#ifdef EPASS_BIGSCREEN_LITE
    printf("[ui] BigScreen Lite LVGL 9.6 + USB(%s) started (builtin_apps=%d boot_app=%s)\n",
           usb_service_mode_name(usb_service_get_mode()),
           epass_apps_native_count(),
           cfg ? syscfg_boot_app_name(cfg->boot_app) : "none");
#else
    printf("[ui] LVGL 9.6 + Cedrus Video + PRTS + USB(%s) + MPy(apps=%d) started (operators=%d)\n",
           usb_service_mode_name(usb_service_get_mode()),
           mpy_app_host_count(),
           g_prts.operator_count);
#endif

    TickType_t last_tick = xTaskGetTickCount();
    while (s_running) {
        s_ui_heartbeat++;
        if (epass_apps_poll_and_run_pending()) {
            /* If Stage-1 hardware wizard just completed without needing reboot,
             * seamlessly launch boot_app or Stage-2 onboarding tutorial next. */
            if (!boot_auto_queued && cfg && cfg->hw_configured == 1U) {
#ifndef EPASS_BIGSCREEN_LITE
                if (cfg->onboarding_done == 0U) {
                    extern void quick_start_set_first_boot_mode(bool is_first_boot);
                    boot_auto_queued = true;
                    quick_start_set_first_boot_mode(true);
                    (void)epass_apps_request_launch(EPASS_APP_QUICK_START, NULL);
                } else
#endif
                if (cfg->boot_app != EPASS_BOOT_APP_NONE) {
                    const char *bslug = syscfg_boot_app_name(cfg->boot_app);
                    epass_app_id_t bid = epass_apps_find_by_slug(bslug);
                    if (bid != EPASS_APP_NONE) {
                        boot_auto_queued = true;
                        (void)epass_apps_request_launch(bid, NULL);
                    }
                }
            }
            last_tick = xTaskGetTickCount();
            continue;
        }
        /* A/B OTA trial confirmation is driven by background heartbeat_task via
         * ui_host_poll_ota_trial_confirm() so foreground blocking boot_app
         * (e.g. bambu_panel / usb_cast) never starves slot confirmation. */
        if (s_usb_dirty_pending && (bsp_timer_get_us64() - s_usb_dirty_us) >= 2500000ULL) {
            if (usb_service_is_transfer_active()) {
                /* Wait until active WebUSB / MTP file upload completes before scanning NAND */
                s_usb_dirty_us = bsp_timer_get_us64();
            }
#ifdef EPASS_BIGSCREEN_LITE
            else {
                uint32_t seq_before = s_usb_dirty_seq;
                (void)vfs_storage_sync_nand();
                if (s_usb_dirty_seq == seq_before) {
                    s_usb_dirty_pending = false;
                }
            }
#else
            else if (g_prts.state == PRTS_STATE_IDLE) {
                extern void displayimg_backend_request_refresh(void);
                uint32_t seq_before = s_usb_dirty_seq;
                (void)vfs_storage_sync_nand();
                /* Async PRTS reload will save catalog cache & rebuild SCREEN_OPLIST once done. */
                (void)ui_host_reload_catalog(vfs_storage_is_sd_mounted());
                (void)epass_apps_rescan();
                mpy_app_host_rescan();
                displayimg_backend_request_refresh();
                screens_rebuild(SCREEN_APPLIST);
                screens_rebuild(SCREEN_FILEMANAGER);
                if (s_usb_dirty_seq == seq_before) {
                    s_usb_dirty_pending = false;
                }
            }
#endif
        }
#ifndef EPASS_BIGSCREEN_LITE
        if (s_deferred_op_switch >= 0 &&
            screens_current() == SCREEN_SPINNER &&
            g_prts.state == PRTS_STATE_IDLE) {
            int idx = s_deferred_op_switch;
            s_deferred_op_switch = -1;
            if (idx < g_prts.operator_count) {
                prts_request_set_operator(&g_prts, idx);
            }
        }
#endif
        /* Phase C4: Poll MUSB FRAME counter every 250ms to detect cable unplug/replug */
        static uint64_t s_last_usb_poll_us = 0;
        uint64_t now_us = bsp_timer_get_us64();
        if (now_us - s_last_usb_poll_us >= 250000ULL) {
            s_last_usb_poll_us = now_us;
            int link_ev = usb_service_poll_frame_link();
            if (link_ev < 0) {
                printf("[usb] cable disconnected (SOF frozen)\n");
            } else if (link_ev > 0) {
                printf("[usb] cable replugged -> active mode=%s\n",
                       usb_service_mode_name(usb_service_get_mode()));
            }
        }
#ifndef EPASS_BIGSCREEN_LITE
        if (!s_handoff_promoted && drm_warpper_is_boot_handoff_ready(&g_drm_warpper)) {
            s_handoff_promoted = true;
        }
        screen_id_t cur = screens_current();
        /* Keep live 60 FPS video animating smoothly behind transparent Next glass panels! */
        bool covered = (cur == SCREEN_DISPLAYIMG);
        mediaplayer_set_background_covered(&g_mediaplayer, covered);
#else
        screen_id_t cur = screens_current();
#endif

        uint32_t wait_ms = lv_timer_handler();
        screens_tick();
#ifdef EPASS_BIGSCREEN_LITE
        bool ui_busy = (cur != SCREEN_MAINMENU) ||
                       s_usb_dirty_pending ||
                       usb_service_is_transfer_active() ||
                       epass_apps_is_running();
#else
        bool ui_busy = (cur != SCREEN_SPINNER) ||
                       (g_prts.state != PRTS_STATE_IDLE) ||
                       overlay_opinfo_is_animating(&g_overlay) ||
                       s_usb_dirty_pending ||
                       usb_service_is_transfer_active() ||
                       (mediaplayer_get_status(&g_mediaplayer) == MP_STATUS_PLAYING) ||
                       mediaplayer_is_high_load(&g_mediaplayer);
#endif
        power_gov_tick(ui_busy);
        if (wait_ms > 15U) wait_ms = 15U;
        if (wait_ms < 5U)  wait_ms = 5U;
        vTaskDelayUntil(&last_tick, pdMS_TO_TICKS(wait_ms));
    }
    vTaskDelete(NULL);
}

int ui_host_start(void)
{
    if (s_ui_task != NULL) {
        return 0;
    }
    /* FreeType OTF outline/autohinting runs either in LVGL draw thread or ui_task;
     * give ui_task 64 KiB + LVGL draw thread 256 KiB (from lv_conf.h). */
    BaseType_t rc = xTaskCreate(ui_task_entry, "lvgl_ui", 16384, NULL, 5, &s_ui_task);
    return (rc == pdPASS) ? 0 : -1;
}

bool ui_host_is_running(void)
{
    return s_running;
}

uint32_t ui_host_get_heartbeat(void)
{
    return s_ui_heartbeat;
}

uint32_t ui_host_get_lv_heartbeat(void)
{
    return s_lv_heartbeat;
}

uint32_t ui_host_get_video_frames(void)
{
#ifdef EPASS_BIGSCREEN_LITE
    return 0U;
#else
    return mediaplayer_get_presented_frames(&g_mediaplayer);
#endif
}

int ui_host_get_video_status(void)
{
#ifdef EPASS_BIGSCREEN_LITE
    return 0;
#else
    return (int)mediaplayer_get_status(&g_mediaplayer);
#endif
}

uint32_t ui_host_get_current_screen(void)
{
    return (uint32_t)screens_current();
}

bool ui_host_is_app_running(void)
{
    return epass_apps_is_running();
}

void ui_host_poll_ota_trial_confirm(void)
{
    if (!s_running || !s_ota_trial_pending || s_ota_confirm_done) {
        return;
    }
    uint64_t up_us = bsp_timer_get_us64() - s_ui_started_us;
    if (up_us < 5000000ULL) {
        return;
    }
    if (usb_service_is_transfer_active()) {
        return;
    }

#ifndef EPASS_BIGSCREEN_LITE
    extern bool epass_theme_launch_anim_is_active(void);
#endif

    bootctrl_trial_health_t th = {
        .uptime_ms = (uint32_t)(up_us / 1000ULL),
#ifdef EPASS_BIGSCREEN_LITE
        .display_handoff_ready = !s_boot_splash_active,
        .storage_mounted = vfs_storage_is_nand_mounted() || vfs_storage_is_sd_mounted(),
        .nand_format_blocked = vfs_storage_is_nand_format_blocked(),
        .video_fatal_error = false,
        .video_paused_or_app_active = true,
        .video_presented_frames = 3U,
#else
        .display_handoff_ready = s_handoff_promoted ||
                                 drm_warpper_is_boot_handoff_ready(&g_drm_warpper) ||
                                 (epass_apps_is_running() && !s_boot_splash_active) ||
                                 epass_theme_launch_anim_is_active(),
        .storage_mounted = vfs_storage_is_nand_mounted() || vfs_storage_is_sd_mounted(),
        .nand_format_blocked = vfs_storage_is_nand_format_blocked(),
        .video_fatal_error = mediaplayer_has_fatal_error(&g_mediaplayer) != 0,
        .video_paused_or_app_active = (screens_current() == SCREEN_DISPLAYIMG) || epass_apps_is_running(),
        .video_presented_frames = mediaplayer_get_presented_frames(&g_mediaplayer),
#endif
    };

    if (bootctrl_trial_health_ready(&th)) {
        s_ota_confirm_done = true;
        (void)ota_confirm_current_slot();
    } else if (up_us >= 30000000ULL) {
        static bool s_ota_gate_warned = false;
        if (!s_ota_gate_warned) {
            s_ota_gate_warned = true;
            printf("[ota] Trial health gate still pending after 30s (handoff=%d stor=%d blk=%d) -> will keep polling\n",
                   th.display_handoff_ready ? 1 : 0,
                   th.storage_mounted ? 1 : 0,
                   th.nand_format_blocked ? 1 : 0);
        }
    }
}

void ui_host_show_screen(const char *name)
{
    if (!s_running || !name) {
        return;
    }
    curr_screen_t target = curr_screen_t_SCREEN_MAINMENU;
    if (strcasecmp(name, "main") == 0 || strcasecmp(name, "mainmenu") == 0) {
        target = curr_screen_t_SCREEN_MAINMENU;
    } else if (strcasecmp(name, "op") == 0 || strcasecmp(name, "oplist") == 0) {
        target = curr_screen_t_SCREEN_OPLIST;
    } else if (strcasecmp(name, "sys") == 0 || strcasecmp(name, "sysinfo") == 0) {
        target = curr_screen_t_SCREEN_SYSINFO;
    } else if (strcasecmp(name, "sys2") == 0 || strcasecmp(name, "sysinfo2") == 0) {
        target = curr_screen_t_SCREEN_SYSINFO2;
    } else if (strcasecmp(name, "set") == 0 || strcasecmp(name, "settings") == 0) {
        target = curr_screen_t_SCREEN_SETTINGS;
    } else if (strcasecmp(name, "app") == 0 || strcasecmp(name, "applist") == 0) {
        target = curr_screen_t_SCREEN_APPLIST;
    } else if (strcasecmp(name, "file") == 0 || strcasecmp(name, "files") == 0) {
        target = curr_screen_t_SCREEN_FILEMANAGER;
    } else if (strcasecmp(name, "img") == 0 || strcasecmp(name, "dispimg") == 0) {
        target = curr_screen_t_SCREEN_DISPLAYIMG;
    } else if (strcasecmp(name, "shell") == 0) {
        target = curr_screen_t_SCREEN_SHELL;
    } else if (strcasecmp(name, "hide") == 0 || strcasecmp(name, "spinner") == 0) {
        target = curr_screen_t_SCREEN_SPINNER;
    } else {
        printf("Unknown screen '%s'. Valid: main, op, sys, sys2, set, app, file, img, shell, hide\n",
               name);
        return;
    }
    key_rtos_notify_remote_activity();
    ui_schedule_screen_transition(target);
}

void ui_host_inject_key(const char *key_name)
{
    if (!s_running || !key_name) {
        return;
    }
    uint32_t k = 0;
    if (strcasecmp(key_name, "left") == 0 || strcasecmp(key_name, "up") == 0 ||
        strcmp(key_name, "1") == 0) {
        k = LV_KEY_LEFT;
    } else if (strcasecmp(key_name, "right") == 0 || strcasecmp(key_name, "down") == 0 ||
               strcmp(key_name, "2") == 0) {
        k = LV_KEY_RIGHT;
    } else if (strcasecmp(key_name, "enter") == 0 || strcasecmp(key_name, "ok") == 0 ||
               strcmp(key_name, "3") == 0) {
        k = LV_KEY_ENTER;
    } else if (strcasecmp(key_name, "esc") == 0 || strcasecmp(key_name, "back") == 0 ||
               strcmp(key_name, "4") == 0) {
        k = LV_KEY_ESC;
    } else if (strcasecmp(key_name, "end") == 0 || strcasecmp(key_name, "pwr") == 0 ||
               strcmp(key_name, "0") == 0) {
        k = EPASS_LV_KEY_PWR_SHORT;
    } else if (strcasecmp(key_name, "pwr_long") == 0 || strcasecmp(key_name, "power_long") == 0 ||
               strcasecmp(key_name, "shutdown") == 0) {
        k = EPASS_LV_KEY_PWR_LONG;
    } else {
        printf("Unknown key '%s'. Valid: left(1), right(2), enter(3), esc(4), pwr(0), pwr_long\n",
               key_name);
        return;
    }
    if (epass_apps_is_running()) {
        epass_apps_inject_key(k);
        return;
    }
    key_rtos_inject(k);
}

void ui_host_print_status(void)
{
    printf("UI: running=%d cur_screen=%d flushes=%lu vsync=%lu bl=%u/255 lradc=%lumV gpadc=%d\n",
           s_running ? 1 : 0,
           (int)screens_current(),
           (unsigned long)s_flush_count,
           (unsigned long)bsp_disp_get_vsync_count(),
           (unsigned)bsp_pwm0_get_backlight(),
           (unsigned long)bsp_lradc_read_mv(),
           bsp_gpadc_read_battery_raw());
}
