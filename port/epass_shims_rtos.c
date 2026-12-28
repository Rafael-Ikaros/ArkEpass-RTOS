#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lvgl.h"
#include "apps/apps.h"
#include "bsp_timer.h"
#include "config.h"
#include "epass_apps/epass_apps_rtos.h"
#include "ff.h"
#include "syscfg.h"
#include "ui/runtime_state.h"
#include "ui/ui_theme.h"
#include "ui_screens/ui_services.h"
#include "utils/cJSON.h"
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

static bool theme_fatfs_exists(const char *fpath)
{
    FILINFO fno;
    return fpath && fpath[0] && (f_stat(fpath, &fno) == FR_OK) && !(fno.fattrib & AM_DIR);
}

void app_theme_resolve_lvgl_path(char *dst, size_t dst_sz, const char *default_path)
{
    if (!dst || dst_sz == 0) {
        return;
    }
    if (!default_path || !default_path[0]) {
        dst[0] = '\0';
        return;
    }

    const char *base = strrchr(default_path, '/');
    base = base ? (base + 1) : default_path;
    const char *tid = ui_theme_id(ui_theme_current());

    if (base && base[0] && tid && tid[0]) {
        char fpath[192];
        /* 1. Theme-specific override on NAND (1:/themes/<id>/<file>) */
        snprintf(fpath, sizeof(fpath), "1:/themes/%s/%s", tid, base);
        if (theme_fatfs_exists(fpath)) {
            snprintf(dst, dst_sz, "A:/mnt/epass-data/themes/%s/%s", tid, base);
            return;
        }
        /* 2. Theme-specific override on SD (0:/themes/<id>/<file>) */
        snprintf(fpath, sizeof(fpath), "0:/themes/%s/%s", tid, base);
        if (theme_fatfs_exists(fpath)) {
            snprintf(dst, dst_sz, "A:/sd/themes/%s/%s", tid, base);
            return;
        }
        /* 3. Shared theme override on NAND/SD */
        snprintf(fpath, sizeof(fpath), "1:/themes/%s", base);
        if (theme_fatfs_exists(fpath)) {
            snprintf(dst, dst_sz, "A:/mnt/epass-data/themes/%s", base);
            return;
        }
        snprintf(fpath, sizeof(fpath), "0:/themes/%s", base);
        if (theme_fatfs_exists(fpath)) {
            snprintf(dst, dst_sz, "A:/sd/themes/%s", base);
            return;
        }
    }

    if (default_path[0] == 'A' && default_path[1] == ':') {
        snprintf(dst, dst_sz, "%s", default_path);
    } else {
        snprintf(dst, dst_sz, "A:%s", default_path);
    }
}

static inline uint16_t theme_rgb888_to_565(uint32_t rgb)
{
    uint32_t r = (rgb >> 16) & 0xFFU;
    uint32_t g = (rgb >> 8)  & 0xFFU;
    uint32_t b = rgb & 0xFFU;
    return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

static bool theme_parse_hex_rgb(const cJSON *obj, const char *key, uint32_t *out)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!it || !cJSON_IsString(it) || !it->valuestring) return false;
    const char *s = it->valuestring;
    if (s[0] == '#') s++;
    else if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
    if (strlen(s) != 6U) return false;
    char *endp = NULL;
    unsigned long v = strtoul(s, &endp, 16);
    if (!endp || *endp != '\0') return false;
    *out = (uint32_t)(v & 0xFFFFFFUL);
    return true;
}

static void theme_read_display_name(const char *dir_root, const char *tid,
                                    char *out_name, size_t out_sz)
{
    snprintf(out_name, out_sz, "%s", tid);
    char jpath[128];
    snprintf(jpath, sizeof(jpath), "%s/%s/theme.json", dir_root, tid);
    FIL fil;
    if (f_open(&fil, jpath, FA_READ) != FR_OK) return;
    FSIZE_t fsz = f_size(&fil);
    if (fsz == 0U || fsz > 8192U) {
        f_close(&fil);
        return;
    }
    char *buf = (char *)malloc((size_t)fsz + 1U);
    if (!buf) {
        f_close(&fil);
        return;
    }
    UINT br = 0;
    FRESULT fr = f_read(&fil, buf, (UINT)fsz, &br);
    f_close(&fil);
    if (fr != FR_OK || br != (UINT)fsz) {
        free(buf);
        return;
    }
    buf[br] = '\0';
    cJSON *root = cJSON_Parse(buf);
    free(buf);
    if (root && cJSON_IsObject(root)) {
        const cJSON *nm = cJSON_GetObjectItemCaseSensitive(root, "name");
        if (nm && cJSON_IsString(nm) && nm->valuestring && nm->valuestring[0]) {
            snprintf(out_name, out_sz, "%s", nm->valuestring);
        }
    }
    cJSON_Delete(root);
}

static int theme_scan_root(const char *root_dir)
{
    DIR dir;
    if (f_opendir(&dir, root_dir) != FR_OK) {
        return 0;
    }
    int added = 0;
    FILINFO fno;
    while (f_readdir(&dir, &fno) == FR_OK && fno.fname[0] != '\0') {
        if (!(fno.fattrib & AM_DIR)) continue;
        if (!syscfg_is_valid_theme_id(fno.fname)) continue;
        if (strcmp(fno.fname, "prts") == 0) continue;

        char chk_tj[128], chk_ep[128];
        snprintf(chk_tj, sizeof(chk_tj), "%s/%s/theme.json", root_dir, fno.fname);
        snprintf(chk_ep, sizeof(chk_ep), "%s/%s/epconfig.json", root_dir, fno.fname);
        if (!theme_fatfs_exists(chk_tj) && !theme_fatfs_exists(chk_ep)) {
            continue;
        }
        char disp_name[64];
        theme_read_display_name(root_dir, fno.fname, disp_name, sizeof(disp_name));
        if (ui_theme_register_external(fno.fname, disp_name)) {
            added++;
        }
    }
    f_closedir(&dir);
    return added;
}

int ui_theme_scan_external_packs(void)
{
    int added = 0;
    added += theme_scan_root("1:/themes");
    added += theme_scan_root("0:/themes");
    return added;
}

bool ui_theme_load_external_override(ui_theme_preset_t *preset)
{
    if (!preset || !preset->id || !preset->id[0]) return false;

    char paths[2][128];
    snprintf(paths[0], sizeof(paths[0]), "1:/themes/%s/theme.json", preset->id);
    snprintf(paths[1], sizeof(paths[1]), "0:/themes/%s/theme.json", preset->id);

    FIL fil;
    bool opened = false;
    for (int i = 0; i < 2; i++) {
        if (f_open(&fil, paths[i], FA_READ) == FR_OK) {
            opened = true;
            break;
        }
    }
    if (!opened) return false;

    FSIZE_t fsz = f_size(&fil);
    if (fsz == 0U || fsz > 8192U) {
        f_close(&fil);
        return false;
    }
    char *buf = (char *)malloc((size_t)fsz + 1U);
    if (!buf) {
        f_close(&fil);
        return false;
    }
    UINT br = 0;
    FRESULT fr = f_read(&fil, buf, (UINT)fsz, &br);
    f_close(&fil);
    if (fr != FR_OK || br != (UINT)fsz) {
        free(buf);
        return false;
    }
    buf[br] = '\0';

    cJSON *root = cJSON_Parse(buf);
    free(buf);
    if (!root || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return false;
    }

    (void)theme_parse_hex_rgb(root, "primary",       &preset->pal[UI_C_PRIMARY]);
    (void)theme_parse_hex_rgb(root, "primary_focus", &preset->pal[UI_C_PRIMARY_FOCUS]);
    (void)theme_parse_hex_rgb(root, "warning",       &preset->pal[UI_C_WARNING]);
    (void)theme_parse_hex_rgb(root, "danger",        &preset->pal[UI_C_DANGER]);
    (void)theme_parse_hex_rgb(root, "danger_focus",  &preset->pal[UI_C_DANGER_FOCUS]);
    (void)theme_parse_hex_rgb(root, "success",       &preset->pal[UI_C_SUCCESS]);
    (void)theme_parse_hex_rgb(root, "accent",        &preset->pal[UI_C_ACCENT]);
    (void)theme_parse_hex_rgb(root, "neutral",       &preset->pal[UI_C_NEUTRAL]);
    (void)theme_parse_hex_rgb(root, "muted",         &preset->pal[UI_C_MUTED]);
    (void)theme_parse_hex_rgb(root, "surface",       &preset->pal[UI_C_SURFACE]);
    (void)theme_parse_hex_rgb(root, "info",          &preset->pal[UI_C_INFO]);
    (void)theme_parse_hex_rgb(root, "on_accent",     &preset->pal[UI_C_ON_ACCENT]);
    (void)theme_parse_hex_rgb(root, "bg",            &preset->pal[UI_C_BG]);
    (void)theme_parse_hex_rgb(root, "text",          &preset->pal[UI_C_TEXT]);
    (void)theme_parse_hex_rgb(root, "accent_secondary", &preset->accent_secondary);

    const cJSON *g = cJSON_GetObjectItemCaseSensitive(root, "glass_opa");
    if (g && cJSON_IsNumber(g) && g->valueint >= 80 && g->valueint <= 255) {
        preset->glass_opa = (uint8_t)g->valueint;
    }
    const cJSON *b = cJSON_GetObjectItemCaseSensitive(root, "border_opa");
    if (b && cJSON_IsNumber(b) && b->valueint >= 0 && b->valueint <= 255) {
        preset->border_opa = (uint8_t)b->valueint;
    }
    const cJSON *dk = cJSON_GetObjectItemCaseSensitive(root, "is_dark");
    if (dk && cJSON_IsBool(dk)) {
        preset->is_dark = cJSON_IsTrue(dk);
    }
    const cJSON *ct = cJSON_GetObjectItemCaseSensitive(root, "code_tag");
    if (ct && cJSON_IsString(ct) && ct->valuestring && ct->valuestring[0]) {
        ui_theme_set_preset_code_tag(preset, ct->valuestring);
    }

    uint32_t rgb = 0U;
    if (theme_parse_hex_rgb(root, "splash_bg", &rgb)) {
        preset->splash_bg_rgb565 = theme_rgb888_to_565(rgb);
    }
    if (theme_parse_hex_rgb(root, "splash_accent", &rgb)) {
        preset->splash_accent_rgb565 = theme_rgb888_to_565(rgb);
    }
    if (theme_parse_hex_rgb(root, "splash_text", &rgb)) {
        preset->splash_text_rgb565 = theme_rgb888_to_565(rgb);
    }

    const cJSON *ts = cJSON_GetObjectItemCaseSensitive(root, "tile_style");
    if (ts && cJSON_IsString(ts) && ts->valuestring) {
        if (strcmp(ts->valuestring, "light") == 0) {
            preset->tile_path    = "lone-tile-1x.png";
            preset->tile_path_2x = "lone-tile-2x.png";
        } else if (strcmp(ts->valuestring, "dark") == 0) {
            preset->tile_path    = "sable-tile-1x.png";
            preset->tile_path_2x = "sable-tile-2x.png";
        }
    } else {
        preset->tile_path    = preset->is_dark ? "sable-tile-1x.png" : "lone-tile-1x.png";
        preset->tile_path_2x = preset->is_dark ? "sable-tile-2x.png" : "lone-tile-2x.png";
    }

    cJSON_Delete(root);
    return true;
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
