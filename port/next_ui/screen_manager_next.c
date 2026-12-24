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
};

static _Atomic(screen_id_t) current = SCREEN_SPINNER;
static lv_group_t *group;
static bool owned, palette_pending;
static int active_theme;
static lv_timer_t *motion;
static int opacity, plane_x, from_alpha, from_x;
static uint32_t motion_start;
enum { REVEAL_MS = 136, UI_PLANE_MOTION_MS = 16 };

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

static void position(int x, int alpha)
{
    opacity = alpha;
    plane_x = x;
    ui_plane_position(x, 0, alpha);
}

static void animate_step(lv_timer_t *timer)
{
    uint32_t elapsed = lv_tick_elaps(motion_start);
    int left = elapsed < REVEAL_MS ? REVEAL_MS - (int)elapsed : 0;
    int weight = left * left;
    position(from_x * weight / (REVEAL_MS * REVEAL_MS),
             255 - (255 - from_alpha) * weight / (REVEAL_MS * REVEAL_MS));
    if (!left) {
        lv_timer_pause(timer);
    }
}

static void reveal(int x)
{
    from_x = x;
    from_alpha = opacity;
    motion_start = lv_tick_get();
    lv_timer_reset(motion);
    lv_timer_resume(motion);
}

static bool hide_page(int edge)
{
    static const int remaining[] = { 192, 80, 0 };
    int start_x = plane_x, start_alpha = opacity;
    lv_timer_pause(motion);
    for (unsigned i = 0; i < sizeof(remaining) / sizeof(remaining[0]); ++i) {
        int weight = remaining[i];
        int x = edge + (start_x - edge) * weight / 256;
        int alpha = start_alpha * weight / 256;
        if (weight && !alpha) continue;
        if (!ui_plane_hide_step(x, alpha)) {
            if (!palette_pending) reveal(plane_x);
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
        position(0, 255);
    } else {
        reveal(entrance);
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
    if (id == SCREEN_OPLIST) {
        oplist_return = (current == SCREEN_SPINNER) ? SCREEN_SPINNER : SCREEN_MAINMENU;
    }
    current = id;
    if (id == SCREEN_SPINNER) {
        owned = false;
        plane_x = 0;
        opacity = 0;
        ui_status_bar_next_refresh();
        load(SCREEN_SPINNER);
        return;
    }
    ui_status_bar_next_refresh();
    draw_page(id, direction * S(16));
}

void screens_tick(void)
{
    if (ui_plane_fade_active()) return;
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
#endif
    if (target == SCREEN_SPINNER || (unsigned)target >= SCREEN_COUNT || !pages[target].create) {
        current = SCREEN_SPINNER;
        owned = false;
        plane_x = 0;
        opacity = 0;
        ui_status_bar_next_refresh();
        load(SCREEN_SPINNER);
        ui_plane_release();
        return;
    }
    current = target;
    owned = true;
    plane_x = 0;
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
    if (screen_confirm_is_shutdown()) {
        screen_confirm_shutdown_cancel();
        return;
    }
#ifdef EPASS_BIGSCREEN_LITE
    if (current != SCREEN_MAINMENU) {
        screen_show(SCREEN_MAINMENU);
    }
#else
    /* Do NOT open Main Menu on power short-press from playback screen;
     * only collapse open UI overlays/menus back to the pass playback screen. */
    if (current != SCREEN_SPINNER) {
        screen_show(SCREEN_SPINNER);
    }
#endif
}

void screens_power_double(void)
{
    if (ui_plane_fade_active() || screen_confirm_is_shutdown() || screen_maintain_busy()) return;
    screen_show(SCREEN_DISPLAYIMG);
}

void screens_power_long(void)
{
    if (ui_plane_fade_active() || screen_confirm_is_shutdown() || screen_maintain_busy()) return;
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
