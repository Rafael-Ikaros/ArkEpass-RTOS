/*
 * FreeRTOS HAL + Platform bridge for upstream rhodesepass/epass-applications.
 *
 * Shares the running FreeRTOS LVGL 9.6 display (Layer 2 RGB565 on 360x640)
 * while muting Pass UI input and pausing background PRTS/overlay so each app
 * runs cleanly inside ui_task_entry with zero extra framebuffer DMA overhead
 * and zero double-lv_init hazards.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

#include "lvgl.h"
#include "bsp_disp.h"
#include "bsp_dma_pool.h"
#include "bsp_i2c.h"
#include "bsp_lradc.h"
#include "bsp_pwm.h"
#include "bsp_timer.h"
#include "syscfg.h"
#include "vfs_storage.h"
#include "epass_apps_rtos.h"
#include "fido/fido_vault.h"

#include "hal_display.h"
#include "hal_input.h"
#include "hal_run.h"

/* App platform headers */
#include "applications/image_viewer/src/port/platform.h"
#include "applications/ebook_reader/src/port/platform.h"
#include "applications/system_maintenance/src/port/platform.h"
#include "applications/quick_start/src/port/platform.h"
#include "applications/video_player/src/port/platform.h"
#include "applications/video_player/src/config.h"

#include "ui_host.h"
extern uint32_t *ui_host_get_scanout_fb(void);

/* ---------- Shared HAL input queue (hardware LRADC + CardKB + CLI inject) ---------- */

#define HAL_IN_Q_CAP 32U

static hal_input_event_t s_in_q[HAL_IN_Q_CAP];
static volatile uint32_t s_in_head = 0;
static volatile uint32_t s_in_tail = 0;
static volatile bool     s_force_stop = false;

static epass_key_t s_hw_debounce_last = EPASS_KEY_NONE;
static epass_key_t s_hw_stable = EPASS_KEY_NONE;
static epass_key_t s_hw_prev = EPASS_KEY_NONE;
static bool        s_hw_pwr_wait_idle = false;
static uint64_t    s_hw_hold_next_us = 0;
static uint64_t    s_last_kb_poll_us = 0;

static void in_q_push(hal_key_t k, bool pressed, bool repeat)
{
    taskENTER_CRITICAL();
    uint32_t next = (s_in_head + 1U) % HAL_IN_Q_CAP;
    if (next != s_in_tail) {
        s_in_q[s_in_head].key = k;
        s_in_q[s_in_head].pressed = pressed;
        s_in_q[s_in_head].repeat = repeat;
        s_in_head = next;
    }
    taskEXIT_CRITICAL();
}

static bool in_q_pop(hal_input_event_t *out)
{
    bool ok = false;
    taskENTER_CRITICAL();
    if (s_in_tail != s_in_head) {
        *out = s_in_q[s_in_tail];
        s_in_tail = (s_in_tail + 1U) % HAL_IN_Q_CAP;
        ok = true;
    }
    taskEXIT_CRITICAL();
    return ok;
}

static bool map_epass_to_hal(epass_key_t ek, hal_key_t *out)
{
    switch (ek) {
    case EPASS_KEY_1: *out = HAL_KEY_1; return true;
    case EPASS_KEY_2: *out = HAL_KEY_2; return true;
    case EPASS_KEY_3: *out = HAL_KEY_3; return true;
    case EPASS_KEY_4: *out = HAL_KEY_4; return true;
    /* EPASS_KEY_0 is the physical Power key (0mV on v0.6): never map it to BACK! */
    default:          return false;
    }
}

void epass_apps_inject_key(uint32_t lv_key)
{
    if (fido_security_lock_is_active()) {
        printf("[fido] blocked in hardware security mode\n");
        return;
    }
    hal_key_t hk;
    switch (lv_key) {
    case LV_KEY_LEFT:  hk = HAL_KEY_1; break;
    case LV_KEY_RIGHT: hk = HAL_KEY_2; break;
    case LV_KEY_ENTER: hk = HAL_KEY_3; break;
    case LV_KEY_ESC:   hk = HAL_KEY_4; break;
    default:           return;
    }
    in_q_push(hk, true, false);
    in_q_push(hk, false, false);
}

void epass_apps_request_stop(void)
{
    s_force_stop = true;
}

void hal_freertos_reset_stop_flag(void)
{
    s_force_stop = false;
}

bool hal_freertos_stop_requested(void)
{
    return s_force_stop;
}

int hal_input_init(hal_input_t *in)
{
    if (!in) return 0;
    memset(in, 0, sizeof(*in));
    in->fd_count = 1;
    s_in_head = s_in_tail = 0;
    syscfg_data_t *cfg = vfs_get_syscfg();
    uint32_t rev = cfg ? cfg->board_rev : EPASS_BOARD_REV_0_6;
    epass_key_t cur = bsp_lradc_poll_key(rev);
    s_hw_debounce_last = cur;
    s_hw_stable = cur;
    s_hw_prev = cur;
    s_hw_pwr_wait_idle = (cur == EPASS_KEY_0);
    s_hw_hold_next_us = bsp_timer_get_us64() + 600000ULL;
    s_last_kb_poll_us = bsp_timer_get_us64();
    return 1;
}

void hal_input_destroy(hal_input_t *in)
{
    if (in) memset(in, 0, sizeof(*in));
}

bool hal_input_next_event(hal_input_t *in, hal_input_event_t *ev)
{
    (void)in;
    if (!ev) return false;

    /* Poll physical LRADC keys with 2-sample debounce + press/release/repeat */
    syscfg_data_t *cfg = vfs_get_syscfg();
    uint32_t rev = cfg ? cfg->board_rev : EPASS_BOARD_REV_0_6;
    epass_key_t raw = bsp_lradc_poll_key(rev);
    if (raw == s_hw_debounce_last) {
        s_hw_stable = raw;
    }
    s_hw_debounce_last = raw;

    uint64_t now = bsp_timer_get_us64();
    /* Guard against LRADC ladder crossover (KEY0 @ 0mV -> KEY4 @ 444mV -> NONE)
     * when releasing the physical power key inside a native/.epapp app. */
    if (s_hw_stable == EPASS_KEY_0) {
        s_hw_pwr_wait_idle = true;
    }
    if (s_hw_pwr_wait_idle) {
        if (s_hw_prev != EPASS_KEY_NONE) {
            hal_key_t hk;
            if (map_epass_to_hal(s_hw_prev, &hk)) {
                in_q_push(hk, false, false);
            }
            s_hw_prev = EPASS_KEY_NONE;
        }
        if (s_hw_stable == EPASS_KEY_NONE && raw == EPASS_KEY_NONE) {
            s_hw_pwr_wait_idle = false;
        }
    } else if (s_hw_stable != s_hw_prev) {
        hal_key_t hk;
        if (s_hw_prev != EPASS_KEY_NONE && map_epass_to_hal(s_hw_prev, &hk)) {
            in_q_push(hk, false, false);
        }
        if (s_hw_stable != EPASS_KEY_NONE && map_epass_to_hal(s_hw_stable, &hk)) {
            in_q_push(hk, true, false);
            s_hw_hold_next_us = now + 450000ULL;
        }
        s_hw_prev = s_hw_stable;
    } else if (s_hw_stable != EPASS_KEY_NONE && now >= s_hw_hold_next_us) {
        hal_key_t hk;
        if (map_epass_to_hal(s_hw_stable, &hk)) {
            in_q_push(hk, true, true);
        }
        s_hw_hold_next_us = now + 150000ULL;
    }

    /* Optional I2C CardKB */
    if (now - s_last_kb_poll_us >= 50000ULL) {
        s_last_kb_poll_us = now;
        uint8_t kb = bsp_cardkb_read_key();
        if (kb != 0U) {
            if (kb == 0xB4U || kb == 0xB5U)      { in_q_push(HAL_KEY_1, true, false); in_q_push(HAL_KEY_1, false, false); }
            else if (kb == 0xB6U || kb == 0xB7U) { in_q_push(HAL_KEY_2, true, false); in_q_push(HAL_KEY_2, false, false); }
            else if (kb == 0x0DU)                { in_q_push(HAL_KEY_3, true, false); in_q_push(HAL_KEY_3, false, false); }
            else if (kb == 0x1BU || kb == 0x08U) { in_q_push(HAL_KEY_4, true, false); in_q_push(HAL_KEY_4, false, false); }
        }
    }

    return in_q_pop(ev);
}

/* ---------- HAL run loop ---------- */

void hal_run(hal_tick_fn tick, void *userdata)
{
    if (!tick) return;
    while (!s_force_stop && tick(userdata)) {
    }
}

void hal_idle(uint32_t ms)
{
    if (ms == 0U) ms = 1U;
    vTaskDelay(pdMS_TO_TICKS(ms));
}

/* ---------- Minimal HAL display stubs (apps use live LVGL display on Layer 2) ---------- */

int hal_display_init(hal_display_t *d)
{
    if (!d) return -1;
    memset(d, 0, sizeof(*d));
    return 0;
}

int hal_display_stop(hal_display_t *d) { (void)d; return 0; }
int hal_display_destroy(hal_display_t *d) { if (d) memset(d, 0, sizeof(*d)); return 0; }

int hal_display_display_size(const hal_display_t *d, int *w, int *h)
{
    (void)d;
    uint32_t sw = DISP_SAFE_WIDTH, sh = DISP_SAFE_HEIGHT;
    bsp_disp_get_safe_size(&sw, &sh);
    if (w) *w = (int)sw;
    if (h) *h = (int)sh;
    return 0;
}

int hal_display_init_layer(hal_display_t *d, int l, int w, int h, hal_display_layer_mode_t m)
{
    if (!d || l < 0 || l > 3) return -1;
    d->layer[l].used = true;
    d->layer[l].width = w;
    d->layer[l].height = h;
    d->layer[l].mode = m;
    return 0;
}

int hal_display_init_layer_ex(hal_display_t *d, int l, int w, int h, hal_display_layer_mode_t m, int q)
{
    (void)q;
    return hal_display_init_layer(d, l, w, h, m);
}

int hal_display_destroy_layer(hal_display_t *d, int l)
{
    if (d && l >= 0 && l <= 3) d->layer[l].used = false;
    return 0;
}

int hal_display_allocate_buffer(hal_display_t *d, int l, hal_buffer_t *buf)
{
    if (!d || l < 0 || l > 3 || !buf) return -1;
    return hal_display_allocate_buffer_sized(d, l, d->layer[l].width, d->layer[l].height, buf);
}

int hal_display_allocate_buffer_sized(hal_display_t *d, int l, int w, int h, hal_buffer_t *buf)
{
    if (!d || l < 0 || l > 3 || !buf || w <= 0 || h <= 0) return -1;
    uint32_t bpp = (d->layer[l].mode == HAL_DISPLAY_LAYER_MODE_ARGB8888) ? 4U : 2U;
    uint32_t pitch = (uint32_t)w * bpp;
    uint32_t sz = pitch * (uint32_t)h;
    void *mem = bsp_dma_pool_alloc(sz, 4096U);
    if (!mem) return -1;
    memset(mem, 0, sz);
    buf->width = (uint32_t)w;
    buf->height = (uint32_t)h;
    buf->pitch = pitch;
    buf->size = sz;
    buf->vaddr = (uint8_t *)mem;
    buf->handle = 1;
    buf->fb_id = 1;
    return 0;
}

int hal_display_free_buffer(hal_display_t *d, int l, hal_buffer_t *buf)
{
    (void)d; (void)l;
    if (buf && buf->vaddr) {
        bsp_dma_pool_free(buf->vaddr);
        memset(buf, 0, sizeof(*buf));
    }
    return 0;
}

int hal_display_mount_layer(hal_display_t *d, int l, int x, int y, hal_buffer_t *buf)
{
    if (!d || l < 0 || l > 3 || !buf || !buf->vaddr) return -1;
    disp_pixfmt_t fmt = (d->layer[l].mode == HAL_DISPLAY_LAYER_MODE_ARGB8888)
        ? DISP_FMT_ARGB8888 : DISP_FMT_RGB565;
    bsp_disp_layer_config(l, l, fmt, (uint32_t)x, (uint32_t)y,
                          buf->width, buf->height, buf->pitch, buf->vaddr, 255, false);
    bsp_disp_layer_enable(l, true);
    bsp_disp_commit();
    return 0;
}

int hal_display_disable_layer_sync(hal_display_t *d, int l)
{
    (void)d;
    bsp_disp_layer_enable(l, false);
    bsp_disp_commit();
    return 0;
}

bool hal_display_layer_can_fade(const hal_display_t *d, int l)
{
    (void)d;
    return (l >= 1 && l <= 3);
}

int hal_display_set_layer_alpha(hal_display_t *d, int l, uint8_t alpha)
{
    (void)d;
    bsp_disp_layer_set_alpha(l, alpha);
    bsp_disp_commit();
    return 0;
}

int hal_display_mount_layer_alpha(hal_display_t *d, int l, int x, int y, hal_buffer_t *buf, uint8_t alpha)
{
    if (!d || l < 0 || l > 3 || !buf || !buf->vaddr) return -1;
    disp_pixfmt_t fmt = (d->layer[l].mode == HAL_DISPLAY_LAYER_MODE_ARGB8888)
        ? DISP_FMT_ARGB8888 : DISP_FMT_RGB565;
    bsp_disp_layer_config(l, l, fmt, (uint32_t)x, (uint32_t)y,
                          buf->width, buf->height, buf->pitch, buf->vaddr, alpha, alpha < 255U);
    bsp_disp_layer_enable(l, true);
    bsp_disp_commit();
    return 0;
}

/* ---------- Shared full-screen LVGL platform helper (image_viewer / ebook / sysmaint / quick_start) ---------- */

static bool fullscreen_platform_bind(hal_display_t *drm, hal_input_t *in,
                                     lv_display_t **out_disp, int *out_w, int *out_h)
{
    hal_display_init(drm);
    hal_input_init(in);
    lv_display_t *disp = lv_display_get_default();
    if (!disp) return false;
    uint32_t sw = DISP_SAFE_WIDTH, sh = DISP_SAFE_HEIGHT;
    bsp_disp_get_safe_size(&sw, &sh);
    *out_disp = disp;
    *out_w = (int)sw;
    *out_h = (int)sh;
    lv_display_set_resolution(disp, (int32_t)sw, (int32_t)sh);
    if (ui_host_get_scanout_fb()) {
        ui_host_bind_ui_layer();
        bsp_disp_layer_enable(2, true);
        bsp_disp_commit();
    }
    return true;
}

/* ---- 1. image_viewer platform ---- */
bool iv_platform_init(iv_platform_t *p)
{
    memset(p, 0, sizeof(*p));
    return fullscreen_platform_bind(&p->drm, &p->input, &p->display, &p->width, &p->height);
}
void iv_platform_destroy(iv_platform_t *p)
{
    hal_input_destroy(&p->input);
    memset(p, 0, sizeof(*p));
}
iv_key_t iv_platform_read_key(iv_platform_t *p)
{
    hal_input_event_t ev;
    while (hal_input_next_event(&p->input, &ev)) {
        if (!ev.pressed) continue;
        switch (ev.key) {
        case HAL_KEY_1: return IV_KEY_PREV;
        case HAL_KEY_2: return IV_KEY_NEXT;
        case HAL_KEY_3: return IV_KEY_ENTER;
        case HAL_KEY_4: return IV_KEY_BACK;
        default: break;
        }
    }
    return IV_KEY_NONE;
}

/* ---- 2. ebook_reader platform ---- */
bool ebook_platform_init(ebook_platform_t *p)
{
    memset(p, 0, sizeof(*p));
    return fullscreen_platform_bind(&p->drm, &p->input, &p->display, &p->width, &p->height);
}
void ebook_platform_destroy(ebook_platform_t *p)
{
    hal_input_destroy(&p->input);
    memset(p, 0, sizeof(*p));
}
ebook_key_t ebook_platform_read_key(ebook_platform_t *p)
{
    hal_input_event_t ev;
    while (hal_input_next_event(&p->input, &ev)) {
        if (!ev.pressed) continue;
        switch (ev.key) {
        case HAL_KEY_1: return EBOOK_KEY_PREV;
        case HAL_KEY_2: return EBOOK_KEY_NEXT;
        case HAL_KEY_3: return EBOOK_KEY_ENTER;
        case HAL_KEY_4: return EBOOK_KEY_BACK;
        default: break;
        }
    }
    return EBOOK_KEY_NONE;
}
void ebook_platform_set_brightness(int level)
{
    if (level < 1) level = 1;
    if (level > 9) level = 9;
    bsp_pwm0_set_brightness_level(level);
}

/* ---- 3. system_maintenance platform ---- */
bool maintenance_platform_init(maintenance_platform_t *p)
{
    memset(p, 0, sizeof(*p));
    return fullscreen_platform_bind(&p->drm, &p->input, &p->display, &p->width, &p->height);
}
void maintenance_platform_destroy(maintenance_platform_t *p)
{
    hal_input_destroy(&p->input);
    memset(p, 0, sizeof(*p));
}
maintenance_key_t maintenance_platform_read_key(maintenance_platform_t *p)
{
    hal_input_event_t ev;
    while (hal_input_next_event(&p->input, &ev)) {
        if (!ev.pressed) continue;
        switch (ev.key) {
        case HAL_KEY_1: return MAINTENANCE_KEY_PREV;
        case HAL_KEY_2: return MAINTENANCE_KEY_NEXT;
        case HAL_KEY_3: return MAINTENANCE_KEY_ENTER;
        case HAL_KEY_4: return MAINTENANCE_KEY_BACK;
        default: break;
        }
    }
    return MAINTENANCE_KEY_NONE;
}
void maintenance_platform_set_brightness(int level)
{
    ebook_platform_set_brightness(level);
}

/* ---- 4. quick_start platform ---- */
bool tutorial_platform_init(tutorial_platform_t *p)
{
    memset(p, 0, sizeof(*p));
    if (!fullscreen_platform_bind(&p->drm, &p->input, &p->display, &p->width, &p->height)) {
        return false;
    }
    /* Optional Layer 3 fade mask skipped to save 450 KiB DMA pool; page switches cleanly */
    p->has_overlay = false;
    return true;
}
void tutorial_platform_destroy(tutorial_platform_t *p)
{
    hal_input_destroy(&p->input);
    memset(p, 0, sizeof(*p));
}
tutorial_key_t tutorial_platform_read_key(tutorial_platform_t *p)
{
    hal_input_event_t ev;
    while (hal_input_next_event(&p->input, &ev)) {
        if (!ev.pressed) continue;
        switch (ev.key) {
        case HAL_KEY_1: return TUTORIAL_KEY_PREV;
        case HAL_KEY_2: return TUTORIAL_KEY_NEXT;
        case HAL_KEY_3: return TUTORIAL_KEY_ENTER;
        case HAL_KEY_4: return TUTORIAL_KEY_BACK;
        default: break;
        }
    }
    return TUTORIAL_KEY_NONE;
}
void tutorial_platform_set_brightness(int level)
{
    ebook_platform_set_brightness(level);
}
void tutorial_platform_overlay_fill(tutorial_platform_t *p, uint16_t rgb565)
{
    (void)p; (void)rgb565;
}
void tutorial_platform_overlay_fade(tutorial_platform_t *p, int from, int to, int ms)
{
    (void)p; (void)from; (void)to; (void)ms;
}

/* ---- 5. video_player platform (bottom RGB565 control bar over DEFE Layer 0 video) ---- */
bool vp_platform_init(vp_platform_t *p)
{
    memset(p, 0, sizeof(*p));
    hal_display_init(&p->drm);
    hal_input_init(&p->input);
    uint32_t sw = DISP_SAFE_WIDTH, sh = DISP_SAFE_HEIGHT;
    bsp_disp_get_safe_size(&sw, &sh);
    p->width = (int)sw;
    p->height = (int)sh;
    p->bar_width = p->width;
    p->bar_height = VP_BAR_HEIGHT_REF * p->width / VP_BAR_WIDTH_REF;
    p->bar_y = p->height - p->bar_height;
    p->display = lv_display_get_default();
    if (!p->display) return false;

    lv_display_set_resolution(p->display, (int32_t)p->bar_width, (int32_t)p->bar_height);
    p->bar_visible = false;
    bsp_disp_layer_enable(2, false);
    bsp_disp_commit();
    return true;
}

void vp_platform_show_bar(vp_platform_t *p, bool show)
{
    if (!p || p->bar_visible == show) return;
    p->bar_visible = show;
    uint32_t *fb = ui_host_get_scanout_fb();
    if (show && fb) {
        bool rgb565 = ui_host_is_rgb565();
        bsp_disp_layer_config(2, 2, rgb565 ? DISP_FMT_RGB565 : DISP_FMT_ARGB8888,
                              bsp_disp_get_safe_offset_x(), (uint32_t)p->bar_y,
                              (uint32_t)p->bar_width, (uint32_t)p->bar_height,
                              (uint32_t)p->bar_width * (rgb565 ? 2U : 4U), fb, 255, false);
        bsp_disp_layer_enable(2, true);
        bsp_disp_commit();
    } else {
        bsp_disp_layer_enable(2, false);
        bsp_disp_commit();
    }
}

bool vp_platform_read_key_event(vp_platform_t *p, vp_key_event_t *ev)
{
    hal_input_event_t hev;
    if (!p || !ev || !hal_input_next_event(&p->input, &hev)) return false;
    switch (hev.key) {
    case HAL_KEY_1: ev->key = VP_KEY_PREV; break;
    case HAL_KEY_2: ev->key = VP_KEY_NEXT; break;
    case HAL_KEY_3: ev->key = VP_KEY_ENTER; break;
    default:        ev->key = VP_KEY_BACK; break;
    }
    ev->pressed = hev.pressed;
    ev->repeat = hev.repeat;
    return true;
}

void vp_platform_destroy(vp_platform_t *p)
{
    if (!p) return;
    bsp_disp_layer_enable(2, false);
    bsp_disp_commit();
    if (p->display) {
        uint32_t sw = DISP_SAFE_WIDTH, sh = DISP_SAFE_HEIGHT;
        bsp_disp_get_safe_size(&sw, &sh);
        lv_display_set_resolution(p->display, (int32_t)sw, (int32_t)sh);
    }
    hal_input_destroy(&p->input);
    memset(p, 0, sizeof(*p));
}
