#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "lvgl.h"
#include "apps/apps.h"
#include "bsp_timer.h"
#include "config.h"
#include "epass_apps/epass_apps_rtos.h"
#include "ui/runtime_state.h"
#include "ui_screens/ui_services.h"
#include "utils/log.h"

apps_t g_apps;

uint64_t log_now_us(void)
{
    return bsp_timer_get_us64();
}

const char *log_level_string(int level)
{
    switch (level) {
        case LOG_TRACE: return "TRACE";
        case LOG_DEBUG: return "DEBUG";
        case LOG_INFO:  return "INFO";
        case LOG_WARN:  return "WARN";
        case LOG_ERROR: return "ERROR";
        case LOG_FATAL: return "FATAL";
        default:        return "LOG";
    }
}

void log_log(int level, const char *file, int line, const char *fmt, ...)
{
    if (level < LOG_INFO) {
        return;
    }
    (void)file;
    (void)line;
    printf("[ui/%s] ", log_level_string(level));
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
}

void log_boot_console(const char *stage)
{
    (void)stage;
}

void log_boot_mark(const char *stage)
{
    (void)stage;
}

void log_boot_markf(const char *fmt, ...)
{
    (void)fmt;
}

void app_exit_set_reason(const char *fmt, ...)
{
    printf("[ui/exit] ");
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
}

void app_theme_resolve_lvgl_path(char *dst, size_t dst_sz, const char *default_path)
{
    if (!dst || dst_sz == 0) {
        return;
    }
    if (!default_path) {
        dst[0] = '\0';
        return;
    }
    if (default_path[0] == 'A' && default_path[1] == ':') {
        snprintf(dst, dst_sz, "%s", default_path);
    } else {
        snprintf(dst, dst_sz, "A:%s", default_path);
    }
}

int apps_try_launch_by_file(apps_t *apps, const char *working_dir, const char *basename)
{
    (void)apps;
    if (epass_apps_try_launch_by_file(working_dir, basename) == 0) {
        return 0;
    }
    printf("[ui] no app registered for file: %s%s\n",
           working_dir ? working_dir : "", basename ? basename : "");
    ui_warning(UI_WARNING_NOT_IMPLEMENTED);
    return -1;
}

void ui_runtime_state_init(void) {}
void ui_runtime_state_shutdown(void) {}

#ifdef EPASS_BIGSCREEN_LITE
/* In full builds, transitions.c provides stb_image; in big-screen lite builds
 * overlay/transitions.c is omitted, so compile JPEG+PNG+GIF memory decoders here
 * for boot_splash (GIF/PNG/JPG) and bambu_panel (MJPEG/JPEG camera frames). */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_GIF
#include "utils/stb_image.h"
#pragma GCC diagnostic pop
#endif
