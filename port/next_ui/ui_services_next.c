/*
 * Cross-task UI services queue for ArkEPass Next (implements drm_app_neo ui_services.h).
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "FreeRTOS.h"
#include "queue.h"
#include "task.h"

#include "bsp_wdt.h"
#include "config.h"
#include "driver/drm_warpper.h"
#include "icons.h"
#include "lvgl.h"
#include "ui/ipc_helper.h"
#include "ui_screens/screen_manager.h"
#include "ui_screens/screens/screen_confirm.h"
#include "ui_screens/screens/screen_warning.h"
#include "ui_screens/ui_backend.h"
#include "ui_screens/ui_services.h"
#include "epass_apps/epass_apps_rtos.h"

#ifndef EPASS_BIGSCREEN_LITE
extern drm_warpper_t g_drm_warpper;
#endif
extern void displayimg_backend_force_path(const char *path);
extern void displayimg_backend_request_refresh(void);

typedef enum {
    SVC_CMD_WARNING = 0,
    SVC_CMD_WARNING_CUSTOM,
    SVC_CMD_CONFIRM,
    SVC_CMD_TRANSITION,
    SVC_CMD_FORCE_DISPIMG,
    SVC_CMD_DISPIMG_RESCAN,
    SVC_CMD_REBUILD_OPLIST,
} svc_cmd_type_t;

typedef struct {
    svc_cmd_type_t type;
    union {
        warning_type_t warn;
        struct {
            char     title[64];
            char     desc[160];
            char     icon[16];
            uint32_t color;
        } custom;
        ui_confirm_type_t confirm;
        screen_id_t       screen;
        char              path[128];
    } u;
} svc_msg_t;

static QueueHandle_t s_queue = NULL;
static lv_timer_t   *s_poll_timer = NULL;
static lv_timer_t   *s_warn_hide_timer = NULL;

static screen_id_t curr_to_id(curr_screen_t s)
{
    switch (s) {
    case curr_screen_t_SCREEN_MAINMENU:    return SCREEN_MAINMENU;
    case curr_screen_t_SCREEN_OPLIST:      return SCREEN_OPLIST;
    case curr_screen_t_SCREEN_SYSINFO:     return SCREEN_SYSINFO;
    case curr_screen_t_SCREEN_SPINNER:     return SCREEN_SPINNER;
    case curr_screen_t_SCREEN_DISPLAYIMG:  return SCREEN_DISPLAYIMG;
    case curr_screen_t_SCREEN_FILEMANAGER: return SCREEN_FILEMANAGER;
    case curr_screen_t_SCREEN_SETTINGS:    return SCREEN_SETTINGS;
    case curr_screen_t_SCREEN_WARNING:     return SCREEN_WARNING;
    case curr_screen_t_SCREEN_CONFIRM:     return SCREEN_CONFIRM;
    case curr_screen_t_SCREEN_APPLIST:     return SCREEN_APPLIST;
    case curr_screen_t_SCREEN_SHELL:       return SCREEN_SHELL;
    default:                               return SCREEN_SPINNER;
    }
}

static curr_screen_t id_to_curr(screen_id_t id)
{
    switch (id) {
    case SCREEN_MAINMENU:    return curr_screen_t_SCREEN_MAINMENU;
    case SCREEN_OPLIST:      return curr_screen_t_SCREEN_OPLIST;
    case SCREEN_SYSINFO:     return curr_screen_t_SCREEN_SYSINFO;
    case SCREEN_SPINNER:     return curr_screen_t_SCREEN_SPINNER;
    case SCREEN_DISPLAYIMG:  return curr_screen_t_SCREEN_DISPLAYIMG;
    case SCREEN_FILEMANAGER: return curr_screen_t_SCREEN_FILEMANAGER;
    case SCREEN_SETTINGS:    return curr_screen_t_SCREEN_SETTINGS;
    case SCREEN_WARNING:     return curr_screen_t_SCREEN_WARNING;
    case SCREEN_CONFIRM:     return curr_screen_t_SCREEN_CONFIRM;
    case SCREEN_APPLIST:     return curr_screen_t_SCREEN_APPLIST;
    case SCREEN_SHELL:       return curr_screen_t_SCREEN_SHELL;
    default:                 return curr_screen_t_SCREEN_SPINNER;
    }
}

static const char *warn_title(warning_type_t type)
{
    switch (type) {
    case UI_WARNING_LOW_BATTERY:        return "电池电量严重不足";
    case UI_WARNING_ASSET_ERROR:        return "部分干员加载失败";
    case UI_WARNING_SD_MOUNT_ERROR:     return "共享数据分区不可用";
    case UI_WARNING_PRTS_CONFLICT:      return "PRTS 冲突";
    case UI_WARNING_NO_ASSETS:          return "没有干员素材";
    case UI_WARNING_NOT_IMPLEMENTED:    return "未实现的功能";
    case UI_WARNING_APP_NO_DIRECT_START:return "APP 不支持直接启动";
    case UI_WARNING_APP_LOAD_ERROR:     return "部分 APP 加载失败";
    case UI_WARNING_APP_ALREADY_RUNNING:return "APP 已经在运行";
    default:                            return "提示";
    }
}

static const char *warn_desc(warning_type_t type)
{
    switch (type) {
    case UI_WARNING_LOW_BATTERY:        return "请尽快连接电源适配器。";
    case UI_WARNING_ASSET_ERROR:        return "请检查干员素材格式。";
    case UI_WARNING_SD_MOUNT_ERROR:     return "请检查数据分区挂载状态。";
    case UI_WARNING_PRTS_CONFLICT:      return "正在切换干员，请稍候重试。";
    case UI_WARNING_NO_ASSETS:          return "请向设备拷入干员素材。";
    case UI_WARNING_NOT_IMPLEMENTED:    return "该功能暂未实现。";
    case UI_WARNING_APP_NO_DIRECT_START:return "请通过文件管理器打开对应文件。";
    case UI_WARNING_APP_LOAD_ERROR:     return "请检查应用配置。";
    case UI_WARNING_APP_ALREADY_RUNNING:return "应用已在运行中。";
    default:                            return "";
    }
}

static void warn_auto_hide_cb(lv_timer_t *t)
{
    (void)t;
    s_warn_hide_timer = NULL;
    if (epass_apps_is_running()) {
        return;
    }
    if (screens_current() == SCREEN_WARNING) {
        screen_show(SCREEN_SPINNER);
    }
}

static void arm_warn_timer(void)
{
    if (s_warn_hide_timer) {
        lv_timer_delete(s_warn_hide_timer);
        s_warn_hide_timer = NULL;
    }
    s_warn_hide_timer = lv_timer_create(warn_auto_hide_cb, 3000, NULL);
    lv_timer_set_repeat_count(s_warn_hide_timer, 1);
}

static void poll_timer_cb(lv_timer_t *t)
{
    (void)t;
    if (!s_queue) return;
    bool app_running = epass_apps_is_running();
    svc_msg_t msg;
    while (xQueueReceive(s_queue, &msg, 0) == pdTRUE) {
        if (app_running) {
            /* Do not hijack the active LVGL screen or DEBE Layer 2 while a foreground
             * app (first-boot wizard, quick start, sysmaint, etc.) owns the display. */
            if (msg.type == SVC_CMD_DISPIMG_RESCAN) {
                displayimg_backend_request_refresh();
            }
            continue;
        }
        switch (msg.type) {
        case SVC_CMD_WARNING:
            screen_warning_show(UI_ICON_TRIANGLE_EXCLAMATION,
                                warn_title(msg.u.warn), warn_desc(msg.u.warn), 0U);
            arm_warn_timer();
            break;
        case SVC_CMD_WARNING_CUSTOM:
            screen_warning_show(msg.u.custom.icon, msg.u.custom.title,
                                msg.u.custom.desc, msg.u.custom.color);
            arm_warn_timer();
            break;
        case SVC_CMD_CONFIRM:
            if (msg.u.confirm == UI_CONFIRM_TYPE_SHUTDOWN) {
                screen_confirm_show_shutdown(NULL, NULL);
            } else {
                screen_confirm_show("确定格式化数据盘？", ui_hook_format_sd);
            }
            break;
        case SVC_CMD_TRANSITION:
            screen_show(msg.u.screen);
            break;
        case SVC_CMD_FORCE_DISPIMG:
            displayimg_backend_force_path(msg.u.path);
            screen_show(SCREEN_DISPLAYIMG);
            break;
        case SVC_CMD_DISPIMG_RESCAN:
            displayimg_backend_request_refresh();
            break;
        case SVC_CMD_REBUILD_OPLIST:
#ifndef EPASS_BIGSCREEN_LITE
            {
                extern bool operator_catalog_save_cache(void);
                (void)operator_catalog_save_cache();
            }
#endif
            screens_rebuild(SCREEN_OPLIST);
            break;
        }
    }
}

static void push_msg(const svc_msg_t *m)
{
    if (s_queue) (void)xQueueSend(s_queue, m, 0);
}

void ui_warning(warning_type_t type)
{
#ifndef EPASS_BIGSCREEN_LITE
    if (!drm_warpper_is_boot_handoff_ready(&g_drm_warpper)) return;
#endif
    svc_msg_t m = { .type = SVC_CMD_WARNING };
    m.u.warn = type;
    push_msg(&m);
}

void ui_warning_playback(int play_result)
{
    (void)play_result;
    ui_warning(UI_WARNING_ASSET_ERROR);
}

void ui_warning_operator_skipped(const char *name, int play_result)
{
    (void)name; (void)play_result;
    ui_warning(UI_WARNING_ASSET_ERROR);
}

void ui_warning_custom(char *title, char *desc, char *icon, uint32_t color)
{
    svc_msg_t m = { .type = SVC_CMD_WARNING_CUSTOM };
    snprintf(m.u.custom.title, sizeof(m.u.custom.title), "%s", title ? title : "");
    snprintf(m.u.custom.desc, sizeof(m.u.custom.desc), "%s", desc ? desc : "");
    snprintf(m.u.custom.icon, sizeof(m.u.custom.icon), "%s", icon ? icon : UI_ICON_QUESTION);
    m.u.custom.color = color;
    push_msg(&m);
}

void ui_confirm(ui_confirm_type_t type)
{
    svc_msg_t m = { .type = SVC_CMD_CONFIRM };
    m.u.confirm = type;
    push_msg(&m);
}

void ui_schedule_screen_transition(curr_screen_t to_screen)
{
    svc_msg_t m = { .type = SVC_CMD_TRANSITION };
    m.u.screen = curr_to_id(to_screen);
    push_msg(&m);
}

void ui_displayimg_force_dispimg(const char *path)
{
    svc_msg_t m = { .type = SVC_CMD_FORCE_DISPIMG };
    snprintf(m.u.path, sizeof(m.u.path), "%s", path ? path : "");
    push_msg(&m);
}

void ui_displayimg_rescan(void)
{
    svc_msg_t m = { .type = SVC_CMD_DISPIMG_RESCAN };
    push_msg(&m);
}

curr_screen_t ui_get_current_screen(void) { return id_to_curr(screens_current()); }
bool ui_is_hidden(void)                   { return screens_current() == SCREEN_SPINNER; }

void ui_services_init(void)
{
    if (!s_queue) {
        s_queue = xQueueCreate(16, sizeof(svc_msg_t));
    }
    if (!s_poll_timer) {
        s_poll_timer = lv_timer_create(poll_timer_cb, 30, NULL);
    }
}

void ui_services_destroy(void)
{
    if (s_warn_hide_timer) { lv_timer_delete(s_warn_hide_timer); s_warn_hide_timer = NULL; }
    if (s_poll_timer)      { lv_timer_delete(s_poll_timer);      s_poll_timer = NULL; }
}

void ui_ipc_helper_init(void) {}
void ui_ipc_helper_destroy(void) {}

void ui_ipc_helper_request(ui_ipc_helper_req_t *req)
{
    if (!req) return;
    if (req->type == UI_IPC_HELPER_REQ_TYPE_REFRESH_OPLIST) {
        svc_msg_t m1 = { .type = SVC_CMD_DISPIMG_RESCAN };
        push_msg(&m1);
        svc_msg_t m2 = { .type = SVC_CMD_REBUILD_OPLIST };
        push_msg(&m2);
    } else if (req->type == UI_IPC_HELPER_REQ_TYPE_REBUILD_OPLIST) {
        svc_msg_t m = { .type = SVC_CMD_REBUILD_OPLIST };
        push_msg(&m);
    }
    if (req->on_heap) {
        free(req);
    }
}
