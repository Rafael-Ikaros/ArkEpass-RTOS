/*
 * ArkEPass Next Screen Manager for FreeRTOS (adapted from drm_app_neo screen_manager.c).
 * Hosts all F1C200s-applicable Next screens + preserved Next-styled Maintenance Shell.
 */

#include "ui_screens/screen_manager.h"
#include "ui_screens/ui_plane.h"
#include "ui_screens/ui_backend.h"
#include "config.h"
#include "ui_metrics.h"
#include "ui_screens/styles.h"
#include "utils/log.h"

#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

#include "ui_screens/screens/screen_mainmenu.h"
#include "ui_screens/screens/screen_oplist.h"
#include "ui_screens/screens/screen_sysinfo.h"
#include "ui_screens/screens/screen_spinner.h"
#include "ui_screens/screens/screen_displayimg.h"
#include "ui_screens/screens/screen_filemanager.h"
#include "ui_screens/screens/screen_settings.h"
#include "ui_screens/screens/screen_clock.h"
#include "ui_screens/screens/screen_applist.h"
#include "ui_screens/screens/screen_catalog.h"
#include "ui_screens/screens/screen_warning.h"
#include "ui_screens/screens/screen_confirm.h"
#include "ui_screens/screens/screen_usbselect.h"
#include "ui_screens/screens/screen_maintain.h"
#ifndef EPASS_BIGSCREEN_LITE
#include "ui_screens/screens/screen_lockhint.h"
#include "bsp_lradc.h"
#include "syscfg.h"
#include "vfs_storage.h"
#endif
#include "next_ui/screen_shell_next.h"
#include "next_ui/ui_status_bar_next.h"

#include "bsp_disp.h"
#include "ui/ui_theme.h"

#include "ui_host.h"
extern uint32_t *ui_host_get_scanout_fb(void);

typedef struct {
    lv_obj_t *(*create)(void);
    void (*tick)(void);
    bool (*key)(uint32_t);
    lv_obj_t *obj;
    bool rebuild;
    bool (*supports_extra_hold)(void);
    void (*extra_hold)(void);
} screen_entry_t;

static screen_entry_t pages[SCREEN_COUNT] = {
    [SCREEN_MAINMENU]    = { screen_mainmenu_create, NULL, screen_mainmenu_key },
    [SCREEN_OPLIST]      = { screen_oplist_create, screen_oplist_tick, screen_oplist_key,
                             .supports_extra_hold = screen_oplist_supports_extra_hold,
                             .extra_hold = screen_oplist_extra_hold },
    [SCREEN_APPLIST]     = { screen_applist_create, screen_applist_tick, screen_applist_key,
                             .supports_extra_hold = screen_applist_supports_extra_hold,
                             .extra_hold = screen_applist_extra_hold },
    [SCREEN_FILEMANAGER] = { screen_filemanager_create, screen_filemanager_tick, screen_filemanager_key },
    [SCREEN_SETTINGS]    = { screen_settings_create, screen_settings_tick, screen_settings_key },
    [SCREEN_SYSINFO]     = { screen_sysinfo_create, screen_sysinfo_tick, screen_sysinfo_key },
    [SCREEN_DISPLAYIMG]  = { screen_displayimg_create, screen_displayimg_tick, screen_displayimg_key },
    [SCREEN_ABOUT]       = { screen_about_create },
    [SCREEN_SPINNER]     = { screen_spinner_create },
    [SCREEN_WARNING]     = { screen_warning_create },
    [SCREEN_CONFIRM]     = { screen_confirm_create },
    [SCREEN_USBSELECT]   = { screen_usbselect_create },
    [SCREEN_MAINTAIN]    = { screen_maintain_create, screen_maintain_tick, screen_maintain_key },
    [SCREEN_CLOCK]       = { screen_clock_create, screen_clock_tick, screen_clock_key },
    [SCREEN_SHELL]       = { screen_shell_create, screen_shell_tick, screen_shell_key },
#ifndef EPASS_BIGSCREEN_LITE
    [SCREEN_LOCKHINT]    = { screen_lockhint_create },
#endif
};

static _Atomic(screen_id_t) current = SCREEN_SPINNER;
static lv_group_t *group;
static bool owned, palette_pending;
static int active_theme;
static lv_timer_t *motion;
static int opacity, plane_x, plane_y, from_alpha, from_x, from_y;
static uint32_t motion_start, motion_dur;
enum { REVEAL_MS = 136, LOCKHINT_REVEAL_MS = 160, UI_PLANE_MOTION_MS = 16 };

#ifndef EPASS_BIGSCREEN_LITE
static struct {
    bool     active;
    bool     holding;
    bool     interrupted;
    bool     autolock_notice;
    bool     autolock_pending_notice;
    bool     prev_enabled;
    uint8_t  release_misses;
    uint32_t hint_since;
    uint32_t hold_start;
    uint32_t last_activity;
} lock_st;

static bool lock_is_key1_held(void)
{
    syscfg_data_t *cfg = vfs_get_syscfg();
    uint32_t rev = cfg ? cfg->board_rev : EPASS_BOARD_REV_0_5;
    return bsp_lradc_poll_key(rev) == EPASS_KEY_1;
}

static bool lock_is_blocking_screen(screen_id_t id)
{
    return id == SCREEN_SPINNER || id == SCREEN_LOCKHINT;
}

static void lock_reset_all(void)
{
    lock_st.active = false;
    lock_st.holding = false;
    lock_st.interrupted = false;
    lock_st.autolock_notice = false;
    lock_st.autolock_pending_notice = false;
    lock_st.release_misses = 0U;
}

static void lock_tick(void)
{
    bool enabled = ui_backend_key_lock_get();
    if (!enabled) {
        bool was_showing_hint = (current == SCREEN_LOCKHINT);
        lock_reset_all();
        lock_st.prev_enabled = false;
        if (was_showing_hint) {
            screen_show(SCREEN_SPINNER);
        }
        return;
    }

    uint32_t now = lv_tick_get();
    if (!lock_st.prev_enabled) {
        lock_st.prev_enabled = true;
        lock_st.last_activity = now;
        lock_st.active = true;
        lock_st.holding = false;
        lock_st.interrupted = false;
        lock_st.autolock_notice = false;
        lock_st.autolock_pending_notice = (current != SCREEN_SPINNER);
    }

    if (lock_st.holding) {
        if (current != SCREEN_LOCKHINT) {
            lock_st.holding = false;
            lock_st.release_misses = 0U;
            return;
        }
        uint32_t held = lv_tick_elaps(lock_st.hold_start);
        uint32_t target = ui_backend_unlock_hold_ms();
        if (lock_is_key1_held()) {
            lock_st.release_misses = 0U;
            if (held >= target) {
                lock_st.active = false;
                lock_st.holding = false;
                lock_st.interrupted = false;
                lock_st.autolock_notice = false;
                lock_st.autolock_pending_notice = false;
                lock_st.last_activity = now;
                screen_show(SCREEN_SPINNER);
            } else {
                screen_lockhint_show_progress(held, target);
            }
        } else {
            /* Short 2-sample / 40ms debounce filters LRADC transition glitches */
            if (held >= 40U) {
                lock_st.release_misses++;
            }
            if (lock_st.release_misses >= 2U) {
                lock_st.holding = false;
                lock_st.release_misses = 0U;
                lock_st.interrupted = true;
                lock_st.autolock_notice = false;
                lock_st.hint_since = now;
                screen_lockhint_show_interrupted();
            }
        }
        return;
    }

    if (current == SCREEN_LOCKHINT) {
        uint32_t tmo = lock_st.interrupted ? 1500U
                     : (lock_st.autolock_notice ? 2000U : 4000U);
        if (lv_tick_elaps(lock_st.hint_since) >= tmo) {
            lock_st.interrupted = false;
            lock_st.autolock_notice = false;
            screen_show(SCREEN_SPINNER);
        }
        return;
    }

    if (!lock_st.active) {
        if (lv_tick_elaps(lock_st.last_activity) >= ui_backend_auto_lock_ms()) {
            lock_st.active = true;
            if (current == SCREEN_SPINNER) {
                lock_st.autolock_notice = true;
                lock_st.interrupted = false;
                lock_st.holding = false;
                lock_st.hint_since = now;
                screen_lockhint_show_locked();
                screen_show(SCREEN_LOCKHINT);
            } else {
                lock_st.autolock_pending_notice = true;
            }
        }
    }
}
#endif

__attribute__((weak)) void ui_hook_shutdown_request(void)
{
    screen_confirm_show_shutdown(NULL, NULL);
}
__attribute__((weak)) void ui_hook_format_sd(void)
{
}

lv_group_t *screens_group(void) { return group; }
screen_id_t screens_current(void) { return current; }
static screen_id_t oplist_return = SCREEN_MAINMENU;
screen_id_t screens_oplist_return_target(void) { return oplist_return; }
bool screens_palette_ready(void) { return !palette_pending; }

static void fit_and_center_root(screen_id_t id, lv_obj_t *root)
{
    if (!root) return;
    uint32_t sw = DISP_SAFE_WIDTH, sh = DISP_SAFE_HEIGHT;
    bsp_disp_get_safe_size(&sw, &sh);
    int content_w = S(UI_BASE_WIDTH);
    int content_h = S(UI_BASE_HEIGHT);
    int pad_x = ((int)sw > content_w) ? (((int)sw - content_w) / 2) : 0;
    int pad_y = ((int)sh > content_h) ? (((int)sh - content_h) / 2) : 0;
    if ((int)sw != content_w || (int)sh != content_h) {
        lv_obj_set_size(root, (int32_t)sw, (int32_t)sh);
        lv_obj_set_style_pad_left(root, pad_x, 0);
        lv_obj_set_style_pad_right(root, pad_x, 0);
        lv_obj_set_style_pad_top(root, pad_y, 0);
        lv_obj_set_style_pad_bottom(root, pad_y, 0);
    }
    if (ui_host_is_rgb565() && id != SCREEN_SPINNER) {
        lv_obj_set_style_bg_color(root, lv_color_hex(0x0E141C), 0);
        lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    }
}

static void load(screen_id_t id)
{
    screen_entry_t *page = &pages[id];
    if (!page->create) {
        return;
    }
    lv_obj_t *old = NULL;
    if (!page->obj || page->rebuild) {
        old = page->obj;
        page->obj = page->create();
        page->rebuild = false;
    }
    fit_and_center_root(id, page->obj);
    lv_screen_load(page->obj);
    if (old) {
        lv_obj_delete(old);
    }
}

static void position_xy(int x, int y, int alpha)
{
    opacity = alpha;
    plane_x = x;
    plane_y = y;
    ui_plane_position(x, y, alpha);
}

static void animate_step(lv_timer_t *timer)
{
    uint32_t dur = motion_dur ? motion_dur : REVEAL_MS;
    uint32_t elapsed = lv_tick_elaps(motion_start);
    int left = elapsed < dur ? (int)(dur - elapsed) : 0;
    int denom = (int)(dur * dur);
    int weight = left * left;
    position_xy(from_x * weight / denom,
                from_y * weight / denom,
                255 - (255 - from_alpha) * weight / denom);
    if (!left) {
        lv_timer_pause(timer);
    }
}

static void reveal_xy(int x, int y, uint32_t dur_ms)
{
    from_x = x;
    from_y = y;
    from_alpha = opacity;
    motion_dur = dur_ms ? dur_ms : REVEAL_MS;
    motion_start = lv_tick_get();
    lv_timer_reset(motion);
    lv_timer_resume(motion);
}

static bool hide_page(int edge)
{
    lv_timer_pause(motion);
#ifndef EPASS_BIGSCREEN_LITE
    if (current == SCREEN_LOCKHINT && !ui_host_is_rgb565()) {
        int target_y = S(120);
        int start_y = plane_y;
        for (int step = 1; step <= 4; ++step) {
            int y = start_y + (target_y - start_y) * step / 4;
            position_xy(0, y, 255);
            (void)bsp_disp_wait_vsync(20U);
        }
        plane_x = 0;
        plane_y = target_y;
        opacity = 0;
        return true;
    }
#endif
    static const int remaining[] = { 192, 80, 0 };
    int start_x = plane_x, start_alpha = opacity;
    plane_y = 0;
    for (unsigned i = 0; i < sizeof(remaining) / sizeof(remaining[0]); ++i) {
        int weight = remaining[i];
        int x = edge + (start_x - edge) * weight / 256;
        int alpha = start_alpha * weight / 256;
        if (weight && !alpha) continue;
        if (!ui_plane_hide_step(x, alpha)) {
            if (!palette_pending) reveal_xy(plane_x, 0, REVEAL_MS);
            return false;
        }
        plane_x = x;
        opacity = alpha;
    }
    return true;
}

static void draw_page(screen_id_t id, int entrance)
{
    uint32_t *fb = ui_host_get_scanout_fb();
    if (fb) {
        memset(fb, 0, ui_host_get_fb_bytes());
    }
#ifndef EPASS_BIGSCREEN_LITE
    if (id == SCREEN_LOCKHINT && !ui_host_is_rgb565()) {
        position_xy(0, S(120), 255);
    }
#endif
    load(id);
    if (pages[id].tick) {
        pages[id].tick();
    }
    lv_obj_t *root = lv_screen_active();
    if (ui_host_is_rgb565() && root) {
        lv_obj_set_style_bg_color(root, lv_color_hex(0x0E141C), 0);
        lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    }
    lv_obj_invalidate(root);
    lv_obj_invalidate(lv_layer_top());
    lv_display_t *display = lv_obj_get_display(root);
    lv_refr_now(display);
    if (pages[id].tick) {
        pages[id].tick();
        lv_refr_now(display);
    }
    if (ui_host_is_rgb565()) {
        position_xy(0, 0, 255);
#ifndef EPASS_BIGSCREEN_LITE
    } else if (id == SCREEN_LOCKHINT) {
        reveal_xy(0, S(120), LOCKHINT_REVEAL_MS);
#endif
    } else {
        reveal_xy(entrance, 0, REVEAL_MS);
    }
}

static bool apply_theme(int requested)
{
    if (requested != active_theme) {
        ui_theme_apply(requested);
        active_theme = requested;
        for (int i = 0; i < SCREEN_COUNT; ++i) {
            pages[i].rebuild = pages[i].obj != NULL;
        }
        palette_pending = owned;
    }
    if (palette_pending && owned && !ui_plane_palette()) return false;
    palette_pending = false;
    return true;
}

void screens_init(void)
{
    group = lv_group_create();
    active_theme = ui_theme_current();
    motion = lv_timer_create(animate_step, UI_PLANE_MOTION_MS, NULL);
    lv_timer_pause(motion);
#ifndef EPASS_BIGSCREEN_LITE
    lock_reset_all();
    lock_st.prev_enabled = ui_backend_key_lock_get();
    lock_st.active = lock_st.prev_enabled;
    lock_st.last_activity = lv_tick_get();
#endif
    load(SCREEN_SPINNER);
}

void screens_touch_feedback(bool down, int position_raw, unsigned progress)
{
    (void)down; (void)position_raw; (void)progress;
}

void screen_show(screen_id_t id)
{
#ifdef EPASS_BIGSCREEN_LITE
    if (id == SCREEN_SPINNER) {
        id = SCREEN_MAINMENU;
    }
#endif
    if (ui_plane_fade_active() || (unsigned)id >= SCREEN_COUNT || !pages[id].create || current == id) {
        return;
    }
    bool back = id == SCREEN_SPINNER || (id == SCREEN_MAINMENU && current != SCREEN_SPINNER);
    int direction = back ? -1 : 1;
    if (owned) {
        if (!hide_page(-direction * S(12))) return;
        if (id == SCREEN_SPINNER && !ui_plane_release()) {
            palette_pending = true;
            return;
        }
        if (id != SCREEN_SPINNER && !apply_theme(ui_backend_theme_get())) return;
    } else {
        apply_theme(ui_backend_theme_get());
        if (!ui_plane_acquire()) return;
        owned = true;
        opacity = 0;
    }
    lv_indev_t *input = lv_indev_active();
    if (input) lv_indev_reset(input, NULL);
    lv_group_remove_all_objs(group);
    lv_group_set_editing(group, false);
    lv_group_set_wrap(group, id != SCREEN_CONFIRM && id != SCREEN_USBSELECT);
    screen_id_t prev = current;
    if (id == SCREEN_OPLIST) {
        oplist_return = (current == SCREEN_SPINNER) ? SCREEN_SPINNER : SCREEN_MAINMENU;
    }
    current = id;
    if (id == SCREEN_SPINNER) {
        owned = false;
        plane_x = 0;
        plane_y = 0;
        opacity = 0;
        ui_status_bar_next_refresh();
        load(SCREEN_SPINNER);
#ifndef EPASS_BIGSCREEN_LITE
        {
            extern bool ui_backend_consume_theme_launch_anim_id(char *out_id, size_t out_sz);
            extern void epass_play_theme_launch_anim_by_id(const char *theme_id);
            char anim_tid[24];
            if (ui_backend_consume_theme_launch_anim_id(anim_tid, sizeof(anim_tid))) {
                epass_play_theme_launch_anim_by_id(anim_tid);
            }
        }
        lock_st.holding = false;
        lock_st.interrupted = false;
        lock_st.autolock_notice = false;
        if (ui_backend_key_lock_get() && prev != SCREEN_LOCKHINT &&
            lock_st.active && lock_st.autolock_pending_notice) {
            lock_st.autolock_pending_notice = false;
            lock_st.autolock_notice = true;
            lock_st.hint_since = lv_tick_get();
            screen_lockhint_show_locked();
            screen_show(SCREEN_LOCKHINT);
        }
#else
        (void)prev;
#endif
        return;
    }
#ifndef EPASS_BIGSCREEN_LITE
    if (id != SCREEN_LOCKHINT) {
        lock_st.holding = false;
        lock_st.interrupted = false;
        lock_st.autolock_notice = false;
        lock_st.last_activity = lv_tick_get();
    }
#else
    (void)prev;
#endif
    ui_status_bar_next_refresh();
    draw_page(id, direction * S(16));
}

void screens_tick(void)
{
    if (ui_plane_fade_active()) return;
#ifndef EPASS_BIGSCREEN_LITE
    lock_tick();
#endif
    int theme = ui_backend_theme_get();
    if (theme != active_theme || palette_pending) {
        if (owned && !hide_page(-S(12))) return;
        if (!apply_theme(theme)) return;
        if (owned) draw_page(current, S(16));
        else load(current);
        return;
    }
    if (pages[current].tick) {
        pages[current].tick();
    }
}

void screens_rebuild(screen_id_t id)
{
    if (id == current && (id == SCREEN_OPLIST || id == SCREEN_APPLIST)) {
        catalog_invalidate(id == SCREEN_APPLIST);
    }
    if ((unsigned)id < SCREEN_COUNT && pages[id].obj) {
        pages[id].rebuild = true;
    }
}

void screens_force_hide_for_app(void)
{
    if (motion) {
        lv_timer_pause(motion);
    }
    owned = true;
    plane_x = 0;
    plane_y = 0;
    opacity = 255;
    uint32_t *fb = ui_host_get_scanout_fb();
    if (fb) {
        memset(fb, 0, ui_host_get_fb_bytes());
    }
    ui_plane_acquire();
}

void screens_restore_after_app(screen_id_t target)
{
    if (motion) {
        lv_timer_pause(motion);
    }
    uint32_t *fb = ui_host_get_scanout_fb();
    if (fb) {
        memset(fb, 0, ui_host_get_fb_bytes());
    }
#ifdef EPASS_BIGSCREEN_LITE
    if (target == SCREEN_SPINNER) {
        target = SCREEN_MAINMENU;
    }
#else
    {
        extern bool ui_backend_has_pending_theme_launch_anim(void);
        if (ui_backend_has_pending_theme_launch_anim()) {
            target = SCREEN_SPINNER;
        }
    }
#endif
    if (target == SCREEN_SPINNER || (unsigned)target >= SCREEN_COUNT || !pages[target].create) {
        current = SCREEN_SPINNER;
        owned = false;
        plane_x = 0;
        plane_y = 0;
        opacity = 0;
        ui_status_bar_next_refresh();
        load(SCREEN_SPINNER);
        ui_plane_release();
#ifndef EPASS_BIGSCREEN_LITE
        {
            extern bool ui_backend_consume_theme_launch_anim_id(char *out_id, size_t out_sz);
            extern void epass_play_theme_launch_anim_by_id(const char *theme_id);
            char anim_tid[24];
            if (ui_backend_consume_theme_launch_anim_id(anim_tid, sizeof(anim_tid))) {
                epass_play_theme_launch_anim_by_id(anim_tid);
            }
        }
        lock_st.holding = false;
        lock_st.interrupted = false;
        lock_st.autolock_notice = false;
        if (!lock_st.active) {
            lock_st.last_activity = lv_tick_get();
        }
#endif
        return;
    }
    current = target;
    owned = true;
    plane_x = 0;
    plane_y = 0;
    opacity = 255;
    ui_plane_acquire();
    ui_status_bar_next_refresh();
    load(target);
    if (pages[target].tick) {
        pages[target].tick();
    }
    lv_obj_t *root = lv_screen_active();
    if (root) {
        lv_obj_invalidate(root);
        lv_obj_invalidate(lv_layer_top());
        lv_refr_now(lv_obj_get_display(root));
    }
    ui_plane_position(0, 0, 255);
}

void screens_power_short(void)
{
    if (ui_plane_fade_active() || screen_maintain_busy()) return;
    /* Short-press power key only dismisses an open shutdown dialog;
     * do NOT jump back to main/playback screen from menus. */
    if (screen_confirm_is_shutdown()) {
#ifndef EPASS_BIGSCREEN_LITE
        lock_st.last_activity = lv_tick_get();
#endif
        screen_confirm_shutdown_cancel();
        return;
    }
#ifndef EPASS_BIGSCREEN_LITE
    if (ui_backend_key_lock_get() && lock_st.active && lock_is_blocking_screen(current)) {
        return;
    }
    lock_st.last_activity = lv_tick_get();
#endif
}

void screens_power_double(void)
{
    if (ui_plane_fade_active() || screen_confirm_is_shutdown() || screen_maintain_busy()) return;
#ifndef EPASS_BIGSCREEN_LITE
    if (ui_backend_key_lock_get() && lock_st.active && lock_is_blocking_screen(current)) {
        return;
    }
    lock_st.last_activity = lv_tick_get();
#endif
    screen_show(SCREEN_DISPLAYIMG);
}

void screens_power_long(void)
{
    if (ui_plane_fade_active() || screen_confirm_is_shutdown() || screen_maintain_busy()) return;
#ifndef EPASS_BIGSCREEN_LITE
    if (ui_backend_key_lock_get() && lock_st.active && lock_is_blocking_screen(current)) {
        return;
    }
    lock_st.last_activity = lv_tick_get();
#endif
    ui_hook_shutdown_request();
}

bool screens_supports_extra_hold(void)
{
    const screen_entry_t *page = &pages[current];
    return page->extra_hold && !ui_plane_fade_active() && !screen_confirm_is_shutdown() &&
           (!page->supports_extra_hold || page->supports_extra_hold());
}

void screens_extra_hold(void)
{
    if (screens_supports_extra_hold()) pages[current].extra_hold();
}

bool screens_handle_key(uint32_t key)
{
    if (ui_plane_fade_active() || key == LV_KEY_END) return true;
#ifndef EPASS_BIGSCREEN_LITE
    if (ui_backend_key_lock_get() && lock_st.active && lock_is_blocking_screen(current)) {
        if (current == SCREEN_LOCKHINT && lock_st.interrupted) {
            return true;
        }
        if (key == LV_KEY_LEFT) {
            uint32_t now = lv_tick_get();
            if (current == SCREEN_SPINNER) {
                lock_st.holding = false;
                lock_st.interrupted = false;
                lock_st.autolock_notice = false;
                lock_st.release_misses = 0U;
                lock_st.hint_since = now;
                screen_lockhint_show_prompt();
                screen_show(SCREEN_LOCKHINT);
            } else if (current == SCREEN_LOCKHINT && lock_st.autolock_notice) {
                lock_st.autolock_notice = false;
                lock_st.holding = false;
                lock_st.release_misses = 0U;
                lock_st.hint_since = now;
                screen_lockhint_show_prompt();
            } else if (current == SCREEN_LOCKHINT && !lock_st.holding &&
                       !lock_st.interrupted && !lock_st.autolock_notice) {
                lock_st.holding = true;
                lock_st.interrupted = false;
                lock_st.autolock_notice = false;
                lock_st.release_misses = 0U;
                lock_st.hold_start = now;
                lock_st.hint_since = now;
                screen_lockhint_show_progress(0U, ui_backend_unlock_hold_ms());
            }
        }
        return true;
    }
    lock_st.last_activity = lv_tick_get();
#endif
    if (screen_confirm_is_shutdown()) {
        if (key == LV_KEY_ESC) {
            screen_confirm_shutdown_cancel();
            return true;
        }
        /* Let LV_KEY_LEFT / LV_KEY_RIGHT / LV_KEY_ENTER drive the 3-choice LVGL group */
        return false;
    }
    if (pages[current].key) return pages[current].key(key);
    if (current == SCREEN_ABOUT) {
        if (key == LV_KEY_ESC || key == LV_KEY_ENTER) screen_show(SCREEN_MAINMENU);
        return true;
    }
    if (current == SCREEN_SPINNER) {
        switch (key) {
        case LV_KEY_LEFT:
        case LV_KEY_RIGHT: screen_show(SCREEN_OPLIST); break;
        case LV_KEY_ENTER: screen_show(SCREEN_DISPLAYIMG); break;
        case LV_KEY_ESC:   screen_show(SCREEN_MAINMENU); break;
        }
        return true;
    }
    if (key == LV_KEY_ESC) {
        if (current == SCREEN_CONFIRM) screen_confirm_escape();
        else if (current == SCREEN_USBSELECT) screen_usbselect_escape();
        else screen_show(SCREEN_MAINMENU);
        return true;
    }
    return false;
}
