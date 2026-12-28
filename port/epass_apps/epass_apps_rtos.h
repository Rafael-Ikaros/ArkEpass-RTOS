#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Built-in core apps vs. Dynamically Installed ".epapp" native packages.
 *
 * Base firmware keeps 3 essential system apps built-in:
 *   Standard: quick_start (快速上手), system_maintenance (系统维护), fido_key (安全密钥)
 *   Lite:     bambu_panel (拓竹副屏), usb_cast (电脑投屏), system_maintenance (系统维护)
 *
 * All optional apps (bilibili, usb_cast, pc_monitor, video_player,
 * image_viewer, ebook_reader, and future community apps) live as relocatable
 * ARM926 ".epapp" packages under:
 *   1:/apps/<slug>/{manifest.json, icon.png, app.epapp}  (Flash data volume)
 *   0:/apps/<slug>/{manifest.json, icon.png, app.epapp}  (TF card)
 * installed/uninstalled cleanly via the Desktop Toolbox over WinUSB EPM!
 */

#ifdef EPASS_BIGSCREEN_LITE
#define EPASS_APP_BUILTIN_COUNT   3
#else
#define EPASS_APP_BUILTIN_COUNT   4
#endif
#define EPASS_APP_MAX_DYNAMIC     32
#define EPASS_APP_FIRSTBOOT_HW    100 /* Internal first-boot HW/screen wizard */

typedef int epass_app_id_t;
#define EPASS_APP_NONE               (-1)
#ifdef EPASS_BIGSCREEN_LITE
#define EPASS_APP_BAMBU_PANEL        (0)
#define EPASS_APP_USB_CAST           (1)
#define EPASS_APP_SYSTEM_MAINTENANCE (2)
#else
#define EPASS_APP_QUICK_START        (0)
#define EPASS_APP_SYSTEM_MAINTENANCE (1)
#define EPASS_APP_FIDO_KEY           (2)
#define EPASS_APP_NFC_WALLET         (3)
#endif

typedef struct {
    epass_app_id_t id;
    const char    *slug;
    const char    *name;
    const char    *desc;
    const char    *version;
    const char    *icon_lvgl_path;
    bool           needs_file;
    bool           is_dynamic;
    bool           from_sd;
} epass_app_meta_t;

/* Pure registry & extension matching (host-testable) */
int  epass_apps_native_count(void);
bool epass_apps_get_meta(int idx, epass_app_meta_t *out);
epass_app_id_t epass_apps_match_extension(const char *filename);
epass_app_id_t epass_apps_find_by_slug(const char *slug);

/* Parse a manifest.json string into dynamic slot fields (host-testable) */
bool epass_apps_register_dynamic_json(const char *slug_hint, const char *json_str,
                                      const char *epapp_ff_path, const char *icon_lvgl_path,
                                      bool from_sd);
void epass_apps_clear_dynamic(void);

#ifndef EPASS_HOST_TEST

/* Scan 1:/apps/ and 0:/apps/ for installed .epapp packages (hot-reload safe) */
int  epass_apps_rescan(void);

/* Queue a native foreground app launch (executed synchronously in ui_task_entry) */
bool epass_apps_request_launch(epass_app_id_t id, const char *file_path);
/* Atomically switch to another native app (stops current running app if busy) */
bool epass_apps_request_switch(epass_app_id_t id, const char *file_path);
int  epass_apps_try_launch_by_file(const char *working_dir, const char *basename);

/* Called from ui_task_entry loop; returns true if a foreground app ran */
bool epass_apps_poll_and_run_pending(void);
bool epass_apps_is_running(void);

/* Inject a key (LV_KEY_LEFT/RIGHT/ENTER/ESC) into the currently running native app */
void epass_apps_inject_key(uint32_t lv_key);

/* Request the currently running native app to exit cleanly */
void epass_apps_request_stop(void);

#ifdef EPASS_BIGSCREEN_LITE
int  bambu_panel_get_live_stats(char *buf, size_t cap);
void bambu_panel_set_vscale_ctrl(uint32_t mode, uint32_t ctrl_raw);
#endif

#endif /* !EPASS_HOST_TEST */
