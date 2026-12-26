/*
 * FreeRTOS epass_game Platform Backend for ArkEPass RTOS (.epapp dynamic games)
 *
 * Allocates double-buffered 64-byte-aligned framebuffers in cacheable SDRAM heap
 * (zero bsp_dma_pool consumption so background PRTS video buffers remain intact),
 * flushes D-Cache cleanly before DEBE Layer 2 scanout, applies Issue #22 DEBE
 * last-line corner pinning on ARGB8888 layers, and translates 4-key HAL input
 * into epass_game edge/repeat states.
 */

#include "epass_game.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

#include "arm926_mem.h"
#include "bsp_disp.h"
#include "bsp_timer.h"
#include "config.h"
#include "hal_input.h"
#include "ui_host.h"

extern bool hal_freertos_stop_requested(void);

typedef struct {
    void               *fb_raw[2];
    void               *fb[2];
    int                 width;
    int                 height;
    int                 pitch;
    game_pixel_format_t format;
    int                 back_idx;
    bool                acquired;

    hal_input_t         input;
    bool                down[GAME_KEY_COUNT];
    bool                pressed[GAME_KEY_COUNT];
    bool                repeated[GAME_KEY_COUNT];
    uint64_t            next_repeat[GAME_KEY_COUNT];
    uint32_t            repeat_delay;
    uint32_t            repeat_interval;
} game_platform_impl_t;

static game_platform_impl_t *get_impl(const game_platform_t *platform)
{
    return platform ? (game_platform_impl_t *)platform->impl : NULL;
}

static bool map_hal_to_game_key(hal_key_t hk, game_key_t *out)
{
    switch (hk) {
    case HAL_KEY_1: *out = GAME_KEY_UP;   return true;
    case HAL_KEY_2: *out = GAME_KEY_DOWN; return true;
    case HAL_KEY_3: *out = GAME_KEY_OK;   return true;
    case HAL_KEY_4: *out = GAME_KEY_BACK; return true;
    default:        return false;
    }
}

uint64_t game_monotonic_ms(void)
{
    return bsp_timer_get_us64() / 1000ULL;
}

bool game_platform_init(game_platform_t *platform)
{
    return game_platform_init_ex(platform, GAME_PIXEL_FORMAT_RGB565);
}

bool game_platform_init_ex(game_platform_t *platform, game_pixel_format_t format)
{
    if (!platform || platform->impl) {
        return false;
    }

    game_platform_impl_t *impl = (game_platform_impl_t *)calloc(1U, sizeof(*impl));
    if (!impl) {
        return false;
    }

    uint32_t sw = DISP_SAFE_WIDTH;
    uint32_t sh = DISP_SAFE_HEIGHT;
    bsp_disp_get_safe_size(&sw, &sh);
    if (sw == 0U) sw = DISP_SAFE_WIDTH;
    if (sh == 0U) sh = DISP_SAFE_HEIGHT;

    uint32_t bpp = (format == GAME_PIXEL_FORMAT_RGB565) ? 2U : 4U;
    uint32_t pitch = sw * bpp;
    size_t fb_bytes = (size_t)pitch * (size_t)sh;

    impl->width = (int)sw;
    impl->height = (int)sh;
    impl->pitch = (int)pitch;
    impl->format = format;
    impl->back_idx = 0;
    impl->acquired = false;
    impl->repeat_delay = 350U;
    impl->repeat_interval = 90U;

    for (int i = 0; i < 2; i++) {
        void *raw = malloc(fb_bytes + 64U);
        if (!raw) {
            for (int j = 0; j < i; j++) {
                free(impl->fb_raw[j]);
            }
            free(impl);
            return false;
        }
        impl->fb_raw[i] = raw;
        impl->fb[i] = (void *)(((uintptr_t)raw + 63U) & ~(uintptr_t)63U);

        game_framebuffer_t fb = {
            .pixels = (uint32_t *)impl->fb[i],
            .width  = impl->width,
            .height = impl->height,
            .pitch  = impl->pitch,
            .format = format,
        };
        game_draw_fill(&fb, 0xFF000000U);
    }

    (void)hal_input_init(&impl->input);
    platform->impl = impl;
    return true;
}

bool game_platform_acquire_frame(game_platform_t *platform,
                                 game_framebuffer_t *framebuffer)
{
    game_platform_impl_t *impl = get_impl(platform);
    if (!impl || !framebuffer || impl->acquired) {
        return false;
    }
    framebuffer->pixels = (uint32_t *)impl->fb[impl->back_idx];
    framebuffer->width  = impl->width;
    framebuffer->height = impl->height;
    framebuffer->pitch  = impl->pitch;
    framebuffer->format = impl->format;
    impl->acquired = true;
    return true;
}

bool game_platform_present(game_platform_t *platform)
{
    game_platform_impl_t *impl = get_impl(platform);
    if (!impl || !impl->acquired) {
        return false;
    }

    void *fb_ptr = impl->fb[impl->back_idx];
    disp_pixfmt_t disp_fmt = (impl->format == GAME_PIXEL_FORMAT_RGB565)
                             ? DISP_FMT_RGB565 : DISP_FMT_ARGB8888;

    if (impl->format == GAME_PIXEL_FORMAT_ARGB8888) {
        bsp_disp_pin_debe_lastline_argb32((uint32_t *)fb_ptr,
                                          (uint32_t)impl->width,
                                          (uint32_t)impl->height);
    }
    arm926_dcache_clean_all();

    bsp_disp_layer_config(DRM_WARPPER_LAYER_UI, 2, disp_fmt,
                          bsp_disp_get_safe_offset_x(), 0U,
                          (uint32_t)impl->width, (uint32_t)impl->height,
                          (uint32_t)impl->pitch, fb_ptr, 255U, true);
    bsp_disp_layer_enable(DRM_WARPPER_LAYER_UI, true);
    bsp_disp_commit();
    (void)bsp_disp_wait_vsync(25U);

    impl->back_idx ^= 1;
    impl->acquired = false;
    return true;
}

void game_platform_destroy(game_platform_t *platform)
{
    game_platform_impl_t *impl = get_impl(platform);
    if (!impl) {
        return;
    }

    hal_input_destroy(&impl->input);

    /* Restore LVGL Layer 2 scanout buffer and wait for DEBE to latch before freeing */
    ui_host_bind_ui_layer();
    bsp_disp_layer_enable(DRM_WARPPER_LAYER_UI, true);
    bsp_disp_commit();
    (void)bsp_disp_wait_vsync(25U);

    for (int i = 0; i < 2; i++) {
        free(impl->fb_raw[i]);
    }
    free(impl);
    platform->impl = NULL;
}

int game_platform_width(const game_platform_t *platform)
{
    game_platform_impl_t *impl = get_impl(platform);
    return impl ? impl->width : 0;
}

int game_platform_height(const game_platform_t *platform)
{
    game_platform_impl_t *impl = get_impl(platform);
    return impl ? impl->height : 0;
}

void game_platform_idle(game_platform_t *platform, uint32_t ms)
{
    (void)platform;
    vTaskDelay(pdMS_TO_TICKS(ms ? ms : 1U));
}

void game_run(game_platform_t *platform, game_tick_fn tick, void *userdata)
{
    (void)platform;
    if (!tick) {
        return;
    }
    while (!hal_freertos_stop_requested() && tick(userdata)) {
    }
}

void game_input_update(game_platform_t *platform)
{
    game_platform_impl_t *impl = get_impl(platform);
    if (!impl) {
        return;
    }

    memset(impl->pressed, 0, sizeof(impl->pressed));
    memset(impl->repeated, 0, sizeof(impl->repeated));

    uint64_t now = game_monotonic_ms();
    hal_input_event_t ev;
    while (hal_input_next_event(&impl->input, &ev)) {
        if (ev.repeat) {
            continue;
        }
        game_key_t k;
        if (!map_hal_to_game_key(ev.key, &k)) {
            continue;
        }
        if (ev.pressed) {
            if (!impl->down[k]) {
                impl->pressed[k] = true;
            }
            impl->down[k] = true;
            impl->next_repeat[k] = now + impl->repeat_delay;
        } else {
            /* Keep impl->pressed[k] intact so same-tick press+release (e.g. CLI inject)
             * is still observed by game_key_pressed() during this tick. */
            impl->down[k] = false;
        }
    }

    for (int k = 0; k < GAME_KEY_COUNT; k++) {
        if (impl->down[k] && now >= impl->next_repeat[k]) {
            impl->repeated[k] = true;
            do {
                impl->next_repeat[k] += impl->repeat_interval;
            } while (now >= impl->next_repeat[k]);
        }
    }
}

void game_input_set_repeat(game_platform_t *platform,
                           uint32_t delay_ms, uint32_t interval_ms)
{
    game_platform_impl_t *impl = get_impl(platform);
    if (!impl) {
        return;
    }
    impl->repeat_delay = delay_ms;
    impl->repeat_interval = interval_ms ? interval_ms : 1U;
}

static bool key_flag(const bool *flags, game_key_t key)
{
    return (int)key >= 0 && (int)key < GAME_KEY_COUNT && flags[key];
}

bool game_key_down(const game_platform_t *platform, game_key_t key)
{
    game_platform_impl_t *impl = get_impl(platform);
    return impl && key_flag(impl->down, key);
}

bool game_key_pressed(const game_platform_t *platform, game_key_t key)
{
    game_platform_impl_t *impl = get_impl(platform);
    return impl && key_flag(impl->pressed, key);
}

bool game_key_repeated(const game_platform_t *platform, game_key_t key)
{
    game_platform_impl_t *impl = get_impl(platform);
    return impl && key_flag(impl->repeated, key);
}
