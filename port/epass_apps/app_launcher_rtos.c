/*
 * Native App Registry, File-Extension Matcher & Foreground App Runner
 * for the 5 selected rhodesepass/epass-applications on ArkEPass FreeRTOS.
 */

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "epass_apps_rtos.h"

static const epass_app_meta_t s_native_apps[EPASS_APP_NATIVE_COUNT] = {
    {
        .id             = EPASS_APP_QUICK_START,
        .slug           = "quick_start",
        .name           = "快速上手",
        .desc           = "新手教程：按键布局、F1C200s 硬件自检与各屏用法",
        .icon_lvgl_path = "A:/root/apps/quick_start/icon.png",
        .needs_file     = false,
    },
    {
        .id             = EPASS_APP_SYSTEM_MAINTENANCE,
        .slug           = "system_maintenance",
        .name           = "系统维护",
        .desc           = "硬件/屏幕版本切换、系统存储总览、TF 格式化与恢复出厂",
        .icon_lvgl_path = "A:/root/apps/system_maintenance/icon.png",
        .needs_file     = false,
    },
    {
        .id             = EPASS_APP_VIDEO_PLAYER,
        .slug           = "video_player",
        .name           = "视频播放器",
        .desc           = "MP4/H.264 硬解播放器，支持暂停、拖动与 SDROT 旋转",
        .icon_lvgl_path = "A:/root/apps/video_player/icon.png",
        .needs_file     = true,
    },
    {
        .id             = EPASS_APP_IMAGE_VIEWER,
        .slug           = "image_viewer",
        .name           = "图片查看器",
        .desc           = "支持 JPG/PNG/BMP/GIF，同目录四键翻页查看",
        .icon_lvgl_path = "A:/root/apps/image_viewer/icon.png",
        .needs_file     = true,
    },
    {
        .id             = EPASS_APP_EBOOK_READER,
        .slug           = "ebook_reader",
        .name           = "电子书阅读器",
        .desc           = "支持 UTF-8 与 GBK 编码 TXT/LOG/JSON/MD 阅读",
        .icon_lvgl_path = "A:/root/apps/ebook_reader/icon.png",
        .needs_file     = true,
    },
};

static bool ext_eq_ci(const char *a, const char *b)
{
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }
    return (*a == '\0' && *b == '\0');
}

int epass_apps_native_count(void)
{
    return (int)EPASS_APP_NATIVE_COUNT;
}

bool epass_apps_get_meta(int idx, epass_app_meta_t *out)
{
    if (!out || idx < 0 || idx >= (int)EPASS_APP_NATIVE_COUNT) {
        return false;
    }
    *out = s_native_apps[idx];
    return true;
}

epass_app_id_t epass_apps_match_extension(const char *filename)
{
    if (!filename || !filename[0]) {
        return EPASS_APP_NONE;
    }
    const char *base = strrchr(filename, '/');
    const char *dot = strrchr(base ? base + 1 : filename, '.');
    if (!dot || !dot[1]) {
        return EPASS_APP_NONE;
    }

    if (ext_eq_ci(dot, ".mp4")) {
        return EPASS_APP_VIDEO_PLAYER;
    }
    if (ext_eq_ci(dot, ".jpg") || ext_eq_ci(dot, ".jpeg") ||
        ext_eq_ci(dot, ".png") || ext_eq_ci(dot, ".bmp") || ext_eq_ci(dot, ".gif")) {
        return EPASS_APP_IMAGE_VIEWER;
    }
    if (ext_eq_ci(dot, ".txt") || ext_eq_ci(dot, ".log") ||
        ext_eq_ci(dot, ".json") || ext_eq_ci(dot, ".md")) {
        return EPASS_APP_EBOOK_READER;
    }
    return EPASS_APP_NONE;
}

epass_app_id_t epass_apps_find_by_slug(const char *slug)
{
    if (!slug) return EPASS_APP_NONE;
    for (int i = 0; i < (int)EPASS_APP_NATIVE_COUNT; i++) {
        if (strcmp(s_native_apps[i].slug, slug) == 0) {
            return s_native_apps[i].id;
        }
    }
    return EPASS_APP_NONE;
}

#ifndef EPASS_HOST_TEST

#include "FreeRTOS.h"
#include "task.h"
#include "lvgl.h"
#include "bsp_disp.h"
#include "key_rtos.h"
#include "next_ui/ui_status_bar_next.h"
#include "prts/prts.h"
#include "render/mediaplayer.h"
#include "ui_screens/screen_manager.h"
#include "ui_screens/ui_services.h"

extern mediaplayer_t g_mediaplayer;
extern prts_t g_prts;
extern void mediaplayer_set_background_covered(mediaplayer_t *mp, bool covered);
extern void mediaplayer_release_dma(mediaplayer_t *mp);
extern uint32_t *ui_host_get_scanout_fb(void);
extern void hal_freertos_reset_stop_flag(void);
extern bool hal_freertos_stop_requested(void);

/* Entry points compiled with -Dmain=app_<slug>_main */
extern int app_quick_start_main(void);
extern int app_system_maintenance_main(void);
extern int app_image_viewer_main(int argc, char **argv);
extern int app_ebook_reader_main(int argc, char **argv);
extern int app_video_player_main(int argc, char **argv);
extern int app_firstboot_hw_main(void);

static volatile epass_app_id_t s_pending_id = EPASS_APP_NONE;
static char s_pending_arg[256];
static volatile screen_id_t s_return_screen = SCREEN_SPINNER;
static volatile bool s_running = false;

bool epass_apps_request_launch(epass_app_id_t id, const char *file_path)
{
    if (id < 0 || id > EPASS_APP_FIRSTBOOT_HW || s_running) {
        return false;
    }
    if (id < EPASS_APP_NATIVE_COUNT && s_native_apps[id].needs_file && (!file_path || !file_path[0])) {
        /* Launch via file manager for file-associated apps without an argument */
        if (id == EPASS_APP_VIDEO_PLAYER) {
            file_path = "/root/res/fallback/loop_1.mp4";
        } else if (id == EPASS_APP_IMAGE_VIEWER) {
            file_path = "/root/res/fallback/pr_glitch.jpg";
        } else if (id == EPASS_APP_EBOOK_READER) {
            file_path = "/mnt/epass-data/boot-animation/README.txt";
        }
    }
    screen_id_t caller_scr = screens_current();
    taskENTER_CRITICAL();
    s_pending_id = id;
    s_return_screen = caller_scr;
    snprintf(s_pending_arg, sizeof(s_pending_arg), "%s", file_path ? file_path : "");
    taskEXIT_CRITICAL();
    return true;
}

int epass_apps_try_launch_by_file(const char *working_dir, const char *basename)
{
    if (!basename || !basename[0]) {
        return -1;
    }
    epass_app_id_t id = epass_apps_match_extension(basename);
    if (id == EPASS_APP_NONE) {
        return -1;
    }
    char full[256];
    const char *wd = (working_dir && working_dir[0]) ? working_dir : "/";
    size_t wlen = strlen(wd);
    if (wlen > 0U && wd[wlen - 1U] == '/') {
        snprintf(full, sizeof(full), "%s%s", wd, basename);
    } else {
        snprintf(full, sizeof(full), "%s/%s", wd, basename);
    }
    return epass_apps_request_launch(id, full) ? 0 : -1;
}

bool epass_apps_is_running(void)
{
    return s_running;
}

bool epass_apps_poll_and_run_pending(void)
{
    epass_app_id_t id;
    screen_id_t return_scr;
    char arg[256];

    taskENTER_CRITICAL();
    id = s_pending_id;
    s_pending_id = EPASS_APP_NONE;
    return_scr = s_return_screen;
    memcpy(arg, s_pending_arg, sizeof(arg));
    taskEXIT_CRITICAL();

    if (id == EPASS_APP_NONE) {
        return false;
    }

    s_running = true;
    hal_freertos_reset_stop_flag();

    const char *app_slug = (id == EPASS_APP_FIRSTBOOT_HW)
        ? "firstboot_hw" : s_native_apps[id].slug;

    printf("[apps] launching '%s' arg='%s' (ret_scr=%d)\n",
           app_slug, arg, (int)return_scr);

    /* 1. Cancel any pending UI plane animation, hide status bar & HWC battery, pause PRTS & overlay. */
    key_rtos_mute(true);
    ui_status_bar_next_set_visible(false);
    screens_force_hide_for_app();
    bsp_disp_hwc_battery_set(false, 0, false, true, 0xFFFFFFFFUL);
    mediaplayer_set_background_covered(&g_mediaplayer, true);
    bsp_disp_layer_enable(1, false); /* Hide PRTS overlay */

    /* For video_player, stop PRTS mediaplayer and free its Cedrus DMA pool buffers */
    bool stopped_bg_mp = false;
    if (id == EPASS_APP_VIDEO_PLAYER) {
        mediaplayer_release_dma(&g_mediaplayer);
        stopped_bg_mp = true;
    }

    /* 2. Switch to an isolated temporary LVGL screen */
    lv_display_t *disp = lv_display_get_default();
    lv_obj_t *prev_scr = lv_screen_active();
    lv_obj_t *app_scr = lv_obj_create(NULL);
    lv_screen_load(app_scr);

    /* 3. Execute the upstream app synchronously inside ui_task */
    char *argv[2] = { (char *)app_slug, arg };
    int rc = 0;
    switch (id) {
    case EPASS_APP_QUICK_START:
        rc = app_quick_start_main();
        break;
    case EPASS_APP_SYSTEM_MAINTENANCE:
        rc = app_system_maintenance_main();
        break;
    case EPASS_APP_IMAGE_VIEWER:
        rc = app_image_viewer_main(2, argv);
        break;
    case EPASS_APP_EBOOK_READER:
        rc = app_ebook_reader_main(2, argv);
        break;
    case EPASS_APP_VIDEO_PLAYER:
        rc = app_video_player_main(2, argv);
        break;
    case EPASS_APP_FIRSTBOOT_HW:
        rc = app_firstboot_hw_main();
        break;
    default:
        rc = -1;
        break;
    }

    printf("[apps] '%s' exited rc=%d\n", app_slug, rc);

    /* 4. Tear down app screen and restore Next UI + PRTS cleanly */
    if (disp) {
        lv_display_set_resolution(disp, DISP_SAFE_WIDTH, DISP_SAFE_HEIGHT);
    }
    if (prev_scr) {
        lv_screen_load(prev_scr);
    }
    if (app_scr) {
        lv_obj_delete(app_scr);
    }

    if (stopped_bg_mp) {
        prts_request_set_operator(&g_prts, g_prts.operator_index);
    }
    mediaplayer_set_background_covered(&g_mediaplayer, return_scr == SCREEN_DISPLAYIMG);
    ui_status_bar_next_set_visible(true);
    screens_restore_after_app(return_scr);
    key_rtos_mute(false);

    s_running = false;
    return true;
}

#endif /* !EPASS_HOST_TEST */
