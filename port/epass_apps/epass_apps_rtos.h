#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    EPASS_APP_NONE               = -1,
    EPASS_APP_QUICK_START        = 0,
    EPASS_APP_SYSTEM_MAINTENANCE = 1,
    EPASS_APP_VIDEO_PLAYER       = 2,
    EPASS_APP_IMAGE_VIEWER       = 3,
    EPASS_APP_EBOOK_READER       = 4,
    EPASS_APP_NATIVE_COUNT       = 5,
    EPASS_APP_FIRSTBOOT_HW       = 5, /* Internal first-boot HW/screen wizard (not in user app list) */
} epass_app_id_t;

typedef struct {
    epass_app_id_t id;
    const char    *slug;
    const char    *name;
    const char    *desc;
    const char    *icon_lvgl_path;
    bool           needs_file;
} epass_app_meta_t;

/* Pure registry & extension matching (host-testable) */
int  epass_apps_native_count(void);
bool epass_apps_get_meta(int idx, epass_app_meta_t *out);
epass_app_id_t epass_apps_match_extension(const char *filename);
epass_app_id_t epass_apps_find_by_slug(const char *slug);

#ifndef EPASS_HOST_TEST

/* Queue a native foreground app launch (executed synchronously in ui_task_entry) */
bool epass_apps_request_launch(epass_app_id_t id, const char *file_path);
int  epass_apps_try_launch_by_file(const char *working_dir, const char *basename);

/* Called from ui_task_entry loop; returns true if a foreground app ran */
bool epass_apps_poll_and_run_pending(void);
bool epass_apps_is_running(void);

/* Inject a key (LV_KEY_LEFT/RIGHT/ENTER/ESC) into the currently running native app */
void epass_apps_inject_key(uint32_t lv_key);

/* Request the currently running native app to exit cleanly */
void epass_apps_request_stop(void);

#endif /* !EPASS_HOST_TEST */
