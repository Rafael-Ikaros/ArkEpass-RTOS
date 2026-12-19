#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "FreeRTOS.h"
#include "queue.h"
#include "task.h"

#include "bsp_wdt.h"
#include "config.h"
#include "driver/drm_warpper.h"
#include "epass_apps/epass_apps_rtos.h"
#include "key_rtos.h"
#include "syscfg.h"
#include "vfs_storage.h"

extern drm_warpper_t g_drm_warpper;
#include "lvgl.h"
#include "ui_screens/displayimg_backend.h"
#include "ui_screens/screen_manager.h"
#include "ui_screens/screens/screen_confirm.h"
#include "ui_screens/screens/screen_warning.h"
#include "ui_screens/ui_backend.h"
#include "ui_screens/ui_services.h"

typedef enum {
    SVC_CMD_WARNING = 0,
    SVC_CMD_WARNING_CUSTOM,
    SVC_CMD_CONFIRM,
    SVC_CMD_TRANSITION,
    SVC_CMD_FORCE_DISPIMG,
    SVC_CMD_DISPIMG_RESCAN,
} svc_cmd_type_t;

typedef struct {
    svc_cmd_type_t type;
    union {
        warning_type_t warn;
        struct {
            char     title[UI_WARNING_MAX_TITLE_LENGTH];
            char     desc[UI_WARNING_MAX_DESC_LENGTH];
            char     icon[UI_WARNING_MAX_ICON_LENGTH];
            uint32_t color;
        } custom;
        ui_confirm_type_t confirm;
        screen_id_t       screen;
        char              path[DISPLAYIMG_MAX_PATH_LENGTH];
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
        case curr_screen_t_SCREEN_SYSINFO2:    return SCREEN_SYSINFO2;
        case curr_screen_t_SCREEN_SHELL:       return SCREEN_SHELL;
        case curr_screen_t_SCREEN_NET:         return SCREEN_SYSINFO2;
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
        case SCREEN_SYSINFO2:    return curr_screen_t_SCREEN_SYSINFO2;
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
        case UI_WARNING_PRTS_CONFLICT:      return "PRTS冲突";
        case UI_WARNING_NO_ASSETS:          return "没有干员素材";
        case UI_WARNING_NOT_IMPLEMENTED:    return "未实现的功能";
        case UI_WARNING_APP_NO_DIRECT_START:return "APP不支持直接启动";
        case UI_WARNING_APP_LOAD_ERROR:     return "部分APP加载失败";
        case UI_WARNING_APP_ALREADY_RUNNING:return "APP已经在后台运行";
        default:                            return "未知错误";
    }
}

static const char *warn_desc(warning_type_t type)
{
    switch (type) {
        case UI_WARNING_LOW_BATTERY:        return "请尽快将您的通行认证终端连接至电源适配器。";
        case UI_WARNING_ASSET_ERROR:        return "请根据日志排查干员素材格式问题";
        case UI_WARNING_SD_MOUNT_ERROR:     return "请检查EPASSDATA分区挂载状态与素材目录绑定状态。";
        case UI_WARNING_PRTS_CONFLICT:      return "正在切换干员，请稍候重试。";
        case UI_WARNING_NO_ASSETS:          return "请向您的通行认证终端下装干员素材。";
        case UI_WARNING_NOT_IMPLEMENTED:    return "我还没写这个功能，要不来git看看帮写写？";
        case UI_WARNING_APP_NO_DIRECT_START:return "请通过文件管理器选择此APP支持的文件";
        case UI_WARNING_APP_LOAD_ERROR:     return "请根据日志检查APP配置文件是否正确";
        case UI_WARNING_APP_ALREADY_RUNNING:return "此APP已在后台运行，可在应用列表界面关闭。";
        default:                            return "为什么你能看到这个告警页面？";
    }
}

static const char *warn_icon(warning_type_t type)
{
    switch (type) {
        case UI_WARNING_LOW_BATTERY:        return UI_ICON_BATTERY_EMPTY;
        case UI_WARNING_ASSET_ERROR:        return UI_ICON_TRIANGLE_EXCLAMATION;
        case UI_WARNING_SD_MOUNT_ERROR:     return UI_ICON_SD_CARD;
        case UI_WARNING_PRTS_CONFLICT:      return UI_ICON_CAR_BURST;
        case UI_WARNING_NO_ASSETS:          return UI_ICON_BORDER_NONE;
        case UI_WARNING_NOT_IMPLEMENTED:    return UI_ICON_CODE_PULL_REQUEST;
        case UI_WARNING_APP_NO_DIRECT_START:return UI_ICON_TRIANGLE_EXCLAMATION;
        case UI_WARNING_APP_LOAD_ERROR:     return UI_ICON_TRIANGLE_EXCLAMATION;
        case UI_WARNING_APP_ALREADY_RUNNING:return UI_ICON_CAR_BURST;
        default:                            return UI_ICON_QUESTION;
    }
}

static uint32_t warn_color(warning_type_t type)
{
    switch (type) {
        case UI_WARNING_LOW_BATTERY:        return UI_COLOR_ERROR;
        case UI_WARNING_ASSET_ERROR:        return UI_COLOR_WARNING;
        case UI_WARNING_SD_MOUNT_ERROR:     return UI_COLOR_ERROR;
        case UI_WARNING_PRTS_CONFLICT:      return UI_COLOR_WARNING;
        case UI_WARNING_NO_ASSETS:          return UI_COLOR_WARNING;
        case UI_WARNING_NOT_IMPLEMENTED:    return UI_COLOR_ERROR;
        case UI_WARNING_APP_NO_DIRECT_START:return UI_COLOR_WARNING;
        case UI_WARNING_APP_LOAD_ERROR:     return UI_COLOR_WARNING;
        case UI_WARNING_APP_ALREADY_RUNNING:return UI_COLOR_WARNING;
        default:                            return UI_COLOR_INFO;
    }
}

static void warn_hide_cb(lv_timer_t *t)
{
    (void)t;
    s_warn_hide_timer = NULL;
    if (screens_current() == SCREEN_WARNING) {
        screen_show(SCREEN_SPINNER);
    }
}

static void show_warning_on_lvgl(const char *icon, const char *title,
                                 const char *desc, uint32_t color)
{
    if (s_warn_hide_timer) {
        lv_timer_delete(s_warn_hide_timer);
        s_warn_hide_timer = NULL;
    }
    screen_warning_show(icon, title, desc, color);
    s_warn_hide_timer = lv_timer_create(warn_hide_cb, 3000, NULL);
    lv_timer_set_repeat_count(s_warn_hide_timer, 1);
}

static void on_confirm_shutdown(void)
{
    printf("[ui] shutdown confirmed -> syncing NAND & resetting via WDT\n");
    epass_safe_reboot();
}

static void on_confirm_format_sd(void)
{
    show_warning_on_lvgl(UI_ICON_TRIANGLE_EXCLAMATION, "暂未启用",
                         "当前阶段禁止格式化存储", 0);
}

static void svc_poll_cb(lv_timer_t *t)
{
    (void)t;
    if (!s_queue) {
        return;
    }
    svc_msg_t msg;
    while (xQueueReceive(s_queue, &msg, 0) == pdTRUE) {
        switch (msg.type) {
            case SVC_CMD_WARNING:
                show_warning_on_lvgl(warn_icon(msg.u.warn),
                                     warn_title(msg.u.warn),
                                     warn_desc(msg.u.warn),
                                     warn_color(msg.u.warn));
                break;
            case SVC_CMD_WARNING_CUSTOM:
                show_warning_on_lvgl(msg.u.custom.icon,
                                     msg.u.custom.title,
                                     msg.u.custom.desc,
                                     msg.u.custom.color);
                break;
            case SVC_CMD_CONFIRM:
                if (msg.u.confirm == UI_CONFIRM_TYPE_SHUTDOWN) {
                    screen_confirm_show("确认关机/重启设备?", on_confirm_shutdown);
                } else if (msg.u.confirm == UI_CONFIRM_TYPE_FORMAT_SD_CARD) {
                    screen_confirm_show("确认格式化 TF 卡?", on_confirm_format_sd);
                } else {
                    show_warning_on_lvgl(UI_ICON_QUESTION, "未实现",
                                         "SRGN 硬件重配未接入", 0);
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
        }
    }
}

static void push_msg(const svc_msg_t *m)
{
    if (!s_queue) {
        return;
    }
    (void)xQueueSend(s_queue, m, 0);
}

void ui_warning(warning_type_t type)
{
    /* Match upstream ui_services_device.c: suppress transient warnings before boot handoff */
    if (!drm_warpper_is_boot_handoff_ready(&g_drm_warpper)) {
        return;
    }
    svc_msg_t m = { .type = SVC_CMD_WARNING };
    m.u.warn = type;
    push_msg(&m);
}

void ui_warning_custom(char *title, char *desc, char *icon, uint32_t color)
{
    svc_msg_t m = { .type = SVC_CMD_WARNING_CUSTOM };
    snprintf(m.u.custom.title, sizeof(m.u.custom.title), "%s", title ? title : "");
    snprintf(m.u.custom.desc, sizeof(m.u.custom.desc), "%s", desc ? desc : "");
    snprintf(m.u.custom.icon, sizeof(m.u.custom.icon), "%s",
             icon ? icon : UI_ICON_QUESTION);
    m.u.custom.color = color;
    push_msg(&m);
}

void ui_confirm(ui_confirm_type_t type)
{
    svc_msg_t m = { .type = SVC_CMD_CONFIRM };
    m.u.confirm = type;
    push_msg(&m);
}

void ui_request_firstboot_select(void)
{
    (void)epass_apps_request_launch(EPASS_APP_SYSTEM_MAINTENANCE, NULL);
}

void ui_request_srgn_config(void)
{
    syscfg_data_t *cfg = vfs_get_syscfg();
    if (!cfg) {
        ui_warning(UI_WARNING_NOT_IMPLEMENTED);
        return;
    }
    cfg->boot_style = (cfg->boot_style == 0U) ? 1U : 0U;
    (void)vfs_save_syscfg();
    if (cfg->boot_style == 1U) {
        ui_warning_custom("srgn 开机引导", "已切换为 Style 1 (srgnboot BIOS 进度条)，下次开机生效。",
                          UI_ICON_QUESTION, 0x1E88E5U);
    } else {
        ui_warning_custom("srgn 开机引导", "已切换为 Style 0 (简洁 Logo + 18帧淡出)，下次开机生效。",
                          UI_ICON_QUESTION, 0x1E88E5U);
    }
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

curr_screen_t ui_get_current_screen(void)
{
    return id_to_curr(screens_current());
}

bool ui_is_hidden(void)
{
    return screens_current() == SCREEN_SPINNER;
}

void ui_services_init(void)
{
    if (!s_queue) {
        s_queue = xQueueCreate(16, sizeof(svc_msg_t));
    }
    if (!s_poll_timer) {
        s_poll_timer = lv_timer_create(svc_poll_cb, 50, NULL);
    }
}

void ui_services_destroy(void)
{
    if (s_warn_hide_timer) {
        lv_timer_delete(s_warn_hide_timer);
        s_warn_hide_timer = NULL;
    }
    if (s_poll_timer) {
        lv_timer_delete(s_poll_timer);
        s_poll_timer = NULL;
    }
    if (s_queue) {
        vQueueDelete(s_queue);
        s_queue = NULL;
    }
}

/* Strong overrides for screen_manager.c weak hooks */
void ui_hook_shutdown_request(void)
{
    ui_confirm(UI_CONFIRM_TYPE_SHUTDOWN);
}

void ui_hook_input_mute(bool mute)
{
    key_rtos_mute(mute);
}

void ui_hook_displayimg_key(uint32_t key)
{
    ui_backend_displayimg_key(key);
}

void ui_hook_restart(void)
{
    printf("[ui] restart requested -> syncing NAND & WDT reboot\n");
    epass_safe_reboot();
}

void ui_hook_format_sd(void)
{
    ui_confirm(UI_CONFIRM_TYPE_FORMAT_SD_CARD);
}
