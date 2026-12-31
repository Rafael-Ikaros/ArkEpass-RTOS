/*
 * ArkEPass App Registry, Dynamic ".epapp" Package Scanner & Foreground Runner
 *
 * Built-in core (3 apps):
 *   Standard: quick_start (快速上手), system_maintenance (系统维护), fido_key (安全密钥)
 *   Lite:     bambu_panel (拓竹副屏), usb_cast (电脑投屏), system_maintenance (系统维护)
 *
 * Dynamically installed optional native apps (".epapp" under 1:/apps/ or 0:/apps/):
 *   - bilibili, usb_cast, pc_monitor, video_player, image_viewer, ebook_reader, ...
 */

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "epass_apps_rtos.h"
#include "utils/cJSON.h"

static const epass_app_meta_t s_builtin_apps[EPASS_APP_BUILTIN_COUNT] = {
#ifdef EPASS_BIGSCREEN_LITE
    {
        .id             = EPASS_APP_BAMBU_PANEL,
        .slug           = "bambu_panel",
        .name           = "拓竹副屏",
        .desc           = "Bambu Lab 打印机实时状态/相机监控，支持竖屏面板与横屏悬浮窗",
        .version        = "内置",
        .icon_lvgl_path = "A:/root/apps/bambu_panel/icon.png",
        .needs_file     = false,
        .is_dynamic     = false,
        .from_sd        = false,
    },
    {
        .id             = EPASS_APP_USB_CAST,
        .slug           = "usb_cast",
        .name           = "电脑投屏",
        .desc           = "60FPS H.264 硬解与免驱 RLE565 桌面副屏，自动切换 RNDIS",
        .version        = "内置",
        .icon_lvgl_path = "A:/root/apps/usb_cast/icon.png",
        .needs_file     = false,
        .is_dynamic     = false,
        .from_sd        = false,
    },
#else
    {
        .id             = EPASS_APP_QUICK_START,
        .slug           = "quick_start",
        .name           = "快速上手",
        .desc           = "新手教程：按键布局、F1C 硬件自检与各屏用法",
        .version        = "内置",
        .icon_lvgl_path = "A:/root/apps/quick_start/icon.png",
        .needs_file     = false,
        .is_dynamic     = false,
        .from_sd        = false,
    },
#endif
    {
        .id             = EPASS_APP_SYSTEM_MAINTENANCE,
        .slug           = "system_maintenance",
        .name           = "系统维护",
        .desc           = "硬件/屏幕版本切换、系统存储总览、TF 格式化与恢复出厂",
        .version        = "内置",
        .icon_lvgl_path = "A:/root/apps/system_maintenance/icon.png",
        .needs_file     = false,
        .is_dynamic     = false,
        .from_sd        = false,
    },
#ifndef EPASS_BIGSCREEN_LITE
    {
        .id             = EPASS_APP_FIDO_KEY,
        .slug           = "fido_key",
        .name           = "物理安全密钥",
        .desc           = "FIDO2/Passkey 硬件密钥与离线 TOTP，纯 HID 隔离模式",
        .version        = "内置",
        .icon_lvgl_path = "A:/root/apps/fido_key/icon.png",
        .needs_file     = false,
        .is_dynamic     = false,
        .from_sd        = false,
    },
    {
        .id             = EPASS_APP_NFC_WALLET,
        .slug           = "nfc_wallet",
        .name           = "NFC 卡包",
        .desc           = "NT3H2111 Type-2 NDEF 标签卡包（预览版）",
        .version        = "预览",
        .icon_lvgl_path = "A:/root/apps/nfc_wallet/icon.png",
        .needs_file     = false,
        .is_dynamic     = false,
        .from_sd        = false,
    },
#endif
};

typedef struct {
    char slug[32];
    char name[48];
    char desc[128];
    char version[16];
    char epapp_ff_path[96];
    char icon_lvgl_path[128];
    char default_file[128];
    char exts[6][12];
    int  ext_count;
    bool needs_file;
    bool needs_dma;
    bool from_sd;
} dyn_app_entry_t;

static dyn_app_entry_t s_dyn_apps[EPASS_APP_MAX_DYNAMIC];
static int             s_dyn_count = 0;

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

void epass_apps_clear_dynamic(void)
{
    memset(s_dyn_apps, 0, sizeof(s_dyn_apps));
    s_dyn_count = 0;
}

bool epass_apps_register_dynamic_json(const char *slug_hint, const char *json_str,
                                      const char *epapp_ff_path, const char *icon_lvgl_path,
                                      bool from_sd)
{
    if (!json_str || !epapp_ff_path || s_dyn_count >= EPASS_APP_MAX_DYNAMIC) {
        return false;
    }
    cJSON *root = cJSON_Parse(json_str);
    if (!root) return false;

    cJSON *jslug = cJSON_GetObjectItemCaseSensitive(root, "slug");
    const char *slug = (cJSON_IsString(jslug) && jslug->valuestring && jslug->valuestring[0])
        ? jslug->valuestring : slug_hint;
    if (!slug || !slug[0]) {
        cJSON_Delete(root);
        return false;
    }

    /* Deduplicate against built-in and already-registered dynamic apps */
    for (int i = 0; i < EPASS_APP_BUILTIN_COUNT; i++) {
        if (strcmp(s_builtin_apps[i].slug, slug) == 0) {
            cJSON_Delete(root);
            return false;
        }
    }
    for (int i = 0; i < s_dyn_count; i++) {
        if (strcmp(s_dyn_apps[i].slug, slug) == 0) {
            cJSON_Delete(root);
            return false;
        }
    }

    dyn_app_entry_t *e = &s_dyn_apps[s_dyn_count];
    memset(e, 0, sizeof(*e));
    snprintf(e->slug, sizeof(e->slug), "%s", slug);

    cJSON *jname = cJSON_GetObjectItemCaseSensitive(root, "name");
    cJSON *jdesc = cJSON_GetObjectItemCaseSensitive(root, "desc");
    cJSON *jver  = cJSON_GetObjectItemCaseSensitive(root, "version");
    cJSON *jnf   = cJSON_GetObjectItemCaseSensitive(root, "needs_file");
    cJSON *jndma = cJSON_GetObjectItemCaseSensitive(root, "needs_dma");
    cJSON *jdef  = cJSON_GetObjectItemCaseSensitive(root, "default_file");
    cJSON *jexts = cJSON_GetObjectItemCaseSensitive(root, "exts");

    snprintf(e->name, sizeof(e->name), "%s",
             (cJSON_IsString(jname) && jname->valuestring && jname->valuestring[0]) ? jname->valuestring : slug);
    snprintf(e->desc, sizeof(e->desc), "%s",
             (cJSON_IsString(jdesc) && jdesc->valuestring) ? jdesc->valuestring : "动态安装应用");
    snprintf(e->version, sizeof(e->version), "%s",
             (cJSON_IsString(jver) && jver->valuestring && jver->valuestring[0]) ? jver->valuestring : "扩展");
    snprintf(e->epapp_ff_path, sizeof(e->epapp_ff_path), "%s", epapp_ff_path);
    snprintf(e->icon_lvgl_path, sizeof(e->icon_lvgl_path), "%s",
             (icon_lvgl_path && icon_lvgl_path[0]) ? icon_lvgl_path : "A:/root/res/defaulticon.png");
    if (cJSON_IsString(jdef) && jdef->valuestring) {
        snprintf(e->default_file, sizeof(e->default_file), "%s", jdef->valuestring);
    }
    e->needs_file = cJSON_IsTrue(jnf);
    e->needs_dma  = cJSON_IsTrue(jndma) ||
                    strcmp(slug, "video_player") == 0 ||
                    strcmp(slug, "usb_cast") == 0 ||
                    strcmp(slug, "bilibili") == 0 ||
                    strcmp(slug, "bambu_panel") == 0;
    e->from_sd = from_sd;

    if (cJSON_IsArray(jexts)) {
        cJSON *it = NULL;
        cJSON_ArrayForEach(it, jexts) {
            if (e->ext_count >= 6) break;
            if (cJSON_IsString(it) && it->valuestring && it->valuestring[0]) {
                snprintf(e->exts[e->ext_count], sizeof(e->exts[0]), "%s", it->valuestring);
                e->ext_count++;
            }
        }
    }

    cJSON_Delete(root);
    s_dyn_count++;
    return true;
}

int epass_apps_native_count(void)
{
    return EPASS_APP_BUILTIN_COUNT + s_dyn_count;
}

bool epass_apps_get_meta(int idx, epass_app_meta_t *out)
{
    if (!out || idx < 0) return false;
    if (idx < EPASS_APP_BUILTIN_COUNT) {
        *out = s_builtin_apps[idx];
        return true;
    }
    int di = idx - EPASS_APP_BUILTIN_COUNT;
    if (di >= s_dyn_count) return false;
    const dyn_app_entry_t *e = &s_dyn_apps[di];
    out->id             = idx;
    out->slug           = e->slug;
    out->name           = e->name;
    out->desc           = e->desc;
    out->version        = e->version;
    out->icon_lvgl_path = e->icon_lvgl_path;
    out->needs_file     = e->needs_file;
    out->is_dynamic     = true;
    out->from_sd        = e->from_sd;
    return true;
}

epass_app_id_t epass_apps_match_extension(const char *filename)
{
    if (!filename || !filename[0]) return EPASS_APP_NONE;
    const char *base = strrchr(filename, '/');
    const char *dot = strrchr(base ? base + 1 : filename, '.');
    if (!dot || !dot[1]) return EPASS_APP_NONE;

    for (int i = 0; i < s_dyn_count; i++) {
        for (int k = 0; k < s_dyn_apps[i].ext_count; k++) {
            if (ext_eq_ci(dot, s_dyn_apps[i].exts[k])) {
                return EPASS_APP_BUILTIN_COUNT + i;
            }
        }
    }
    return EPASS_APP_NONE;
}

epass_app_id_t epass_apps_find_by_slug(const char *slug)
{
    if (!slug) return EPASS_APP_NONE;
    for (int i = 0; i < EPASS_APP_BUILTIN_COUNT; i++) {
        if (strcmp(s_builtin_apps[i].slug, slug) == 0) {
            return s_builtin_apps[i].id;
        }
    }
    for (int i = 0; i < s_dyn_count; i++) {
        if (strcmp(s_dyn_apps[i].slug, slug) == 0) {
            return EPASS_APP_BUILTIN_COUNT + i;
        }
    }
    return EPASS_APP_NONE;
}

#ifndef EPASS_HOST_TEST

#include "FreeRTOS.h"
#include "task.h"
#include "lvgl.h"
#include "bsp_disp.h"
#include "bsp_timer.h"
#ifndef EPASS_BIGSCREEN_LITE
#include "epapp_loader.h"
#include "prts/prts.h"
#include "render/mediaplayer.h"
#endif
#include "ff.h"
#include "hal_input.h"
#include "key_rtos.h"
#include "next_ui/ui_status_bar_next.h"
#include "power_gov.h"
#include "ui/font_registry.h"
#include "ui_screens/screen_manager.h"
#include "ui_screens/ui_services.h"

#ifndef EPASS_BIGSCREEN_LITE
extern mediaplayer_t g_mediaplayer;
extern prts_t g_prts;
extern void mediaplayer_set_background_covered(mediaplayer_t *mp, bool covered);
extern void mediaplayer_release_dma(mediaplayer_t *mp);
extern void ui_host_release_bg_dma(void);
extern void ui_host_restore_bg_dma(void);
extern int app_quick_start_main(void);
extern int app_fido_key_main(void);
extern int app_nfc_wallet_main(void);
#else
extern int app_bambu_panel_main(void);
extern int app_usb_cast_main(void);
#endif
extern uint32_t *ui_host_get_scanout_fb(void);
extern void ui_host_set_landscape(bool landscape);
extern void hal_freertos_reset_stop_flag(void);
extern bool hal_freertos_stop_requested(void);

extern int app_system_maintenance_main(void);
extern int app_firstboot_hw_main(void);

static volatile epass_app_id_t s_pending_id = EPASS_APP_NONE;
static char s_pending_arg[256];
#ifdef EPASS_BIGSCREEN_LITE
static volatile screen_id_t s_return_screen = SCREEN_MAINMENU;
#else
static volatile screen_id_t s_return_screen = SCREEN_SPINNER;
#endif
static volatile bool s_running = false;

#ifndef EPASS_BIGSCREEN_LITE
static void scan_epapp_root(const char *ff_root, const char *lvgl_prefix, bool from_sd)
{
    DIR dir;
    if (f_opendir(&dir, ff_root) != FR_OK) {
        return;
    }
    FILINFO fno;
    while (s_dyn_count < EPASS_APP_MAX_DYNAMIC && f_readdir(&dir, &fno) == FR_OK && fno.fname[0]) {
        if (!(fno.fattrib & AM_DIR) || fno.fname[0] == '.') continue;

        char man_path[128], bin_path[128], ico_ff[128], ico_lv[160];
        snprintf(man_path, sizeof(man_path), "%s/%s/manifest.json", ff_root, fno.fname);
        snprintf(bin_path, sizeof(bin_path), "%s/%s/app.epapp", ff_root, fno.fname);
        snprintf(ico_ff,   sizeof(ico_ff),   "%s/%s/icon.png", ff_root, fno.fname);

        FILINFO st;
        if (f_stat(bin_path, &st) != FR_OK || (st.fattrib & AM_DIR) || st.fsize < EPAPP_HDR_SIZE) {
            continue;
        }

        FIL mf;
        if (f_open(&mf, man_path, FA_READ) != FR_OK) continue;
        char jbuf[1024];
        UINT br = 0;
        memset(jbuf, 0, sizeof(jbuf));
        (void)f_read(&mf, jbuf, sizeof(jbuf) - 1U, &br);
        f_close(&mf);

        const char *ico_use = "A:/root/res/defaulticon.png";
        if (f_stat(ico_ff, &st) == FR_OK && !(st.fattrib & AM_DIR) && st.fsize > 32U) {
            snprintf(ico_lv, sizeof(ico_lv), "A:%s/%s/icon.png", lvgl_prefix, fno.fname);
            ico_use = ico_lv;
        }
        if (epass_apps_register_dynamic_json(fno.fname, jbuf, bin_path, ico_use, from_sd)) {
            printf("[apps] discovered .epapp '%s' (%s)\n", fno.fname, bin_path);
        }
    }
    f_closedir(&dir);
}
#endif

int epass_apps_rescan(void)
{
    epass_apps_clear_dynamic();
#ifndef EPASS_BIGSCREEN_LITE
    scan_epapp_root("1:/apps", "/mnt/epass-data/apps", false);
    scan_epapp_root("0:/apps", "/sd/apps", true);
#endif
    printf("[apps] registry ready: %d builtin + %d installed .epapp\n",
           EPASS_APP_BUILTIN_COUNT, s_dyn_count);
    return s_dyn_count;
}

bool epass_apps_request_launch(epass_app_id_t id, const char *file_path)
{
    if (s_running) return false;
    if (id != EPASS_APP_FIRSTBOOT_HW && (id < 0 || id >= epass_apps_native_count())) {
        return false;
    }

    if (id >= EPASS_APP_BUILTIN_COUNT && id != EPASS_APP_FIRSTBOOT_HW) {
        const dyn_app_entry_t *e = &s_dyn_apps[id - EPASS_APP_BUILTIN_COUNT];
        if (e->needs_file && (!file_path || !file_path[0]) && e->default_file[0]) {
            file_path = e->default_file;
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

bool epass_apps_request_switch(epass_app_id_t id, const char *file_path)
{
    if (id != EPASS_APP_FIRSTBOOT_HW && (id < 0 || id >= epass_apps_native_count())) {
        return false;
    }
    if (!s_running) {
        return epass_apps_request_launch(id, file_path);
    }

    if (id >= EPASS_APP_BUILTIN_COUNT && id != EPASS_APP_FIRSTBOOT_HW) {
        const dyn_app_entry_t *e = &s_dyn_apps[id - EPASS_APP_BUILTIN_COUNT];
        if (e->needs_file && (!file_path || !file_path[0]) && e->default_file[0]) {
            file_path = e->default_file;
        }
    }

    taskENTER_CRITICAL();
    s_pending_id = id;
#ifdef EPASS_BIGSCREEN_LITE
    s_return_screen = SCREEN_MAINMENU;
#endif
    snprintf(s_pending_arg, sizeof(s_pending_arg), "%s", file_path ? file_path : "");
    taskEXIT_CRITICAL();
    epass_apps_request_stop();
    return true;
}

int epass_apps_try_launch_by_file(const char *working_dir, const char *basename)
{
    if (!basename || !basename[0]) return -1;
    epass_app_id_t id = epass_apps_match_extension(basename);
    if (id == EPASS_APP_NONE) return -1;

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

#ifndef EPASS_BIGSCREEN_LITE
static void show_epapp_load_error(lv_obj_t *app_scr, const char *app_name,
                                  const char *err_msg, const char *epapp_path)
{
    if (!app_scr) return;

    uint32_t sw = DISP_SAFE_WIDTH, sh = DISP_SAFE_HEIGHT;
    bsp_disp_get_safe_size(&sw, &sh);
    int sc = (sw >= 640U) ? 2 : 1;

    bsp_disp_layer_enable(2, true);
    lv_obj_clean(app_scr);
    lv_obj_set_style_bg_color(app_scr, lv_color_hex(0x0B1018U), 0);
    lv_obj_set_style_bg_opa(app_scr, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(app_scr, false);

    int card_w = (int)sw - 36 * sc;
    if (card_w < 200) card_w = 200;

    lv_obj_t *card = lv_obj_create(app_scr);
    lv_obj_remove_style_all(card);
    lv_obj_set_width(card, card_w);
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(card, lv_color_hex(0x141E2DU), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(0xEF4444U), 0);
    lv_obj_set_style_border_width(card, 2 * sc, 0);
    lv_obj_set_style_radius(card, 4 * sc, 0);
    lv_obj_set_style_pad_all(card, 16 * sc, 0);
    lv_obj_set_style_pad_row(card, 8 * sc, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_center(card);

    const lv_font_t *ft_title = font_get(FONT_TITLE, 18 * sc);
    const lv_font_t *ft_sub   = font_get(FONT_TITLE, 14 * sc);
    const lv_font_t *ft_body  = font_get(FONT_BODY, 13 * sc);
    const lv_font_t *ft_small = font_get(FONT_BODY, 11 * sc);
    if (!ft_title) ft_title = lv_font_get_default();
    if (!ft_sub)   ft_sub   = lv_font_get_default();
    if (!ft_body)  ft_body  = lv_font_get_default();
    if (!ft_small) ft_small = lv_font_get_default();

    int inner_w = card_w - 32 * sc;

    lv_obj_t *l_hdr = lv_label_create(card);
    lv_label_set_text(l_hdr, "应用启动失败");
    lv_obj_set_style_text_font(l_hdr, ft_title, 0);
    lv_obj_set_style_text_color(l_hdr, lv_color_hex(0xF87171U), 0);

    lv_obj_t *l_name = lv_label_create(card);
    lv_label_set_text(l_name, (app_name && app_name[0]) ? app_name : "动态应用");
    lv_obj_set_style_text_font(l_name, ft_sub, 0);
    lv_obj_set_style_text_color(l_name, lv_color_hex(0xF1F5F9U), 0);
    lv_obj_set_width(l_name, inner_w);
    lv_obj_set_style_text_align(l_name, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(l_name, LV_LABEL_LONG_WRAP);

    lv_obj_t *l_err = lv_label_create(card);
    lv_label_set_text(l_err, (err_msg && err_msg[0]) ? err_msg : "模块加载失败");
    lv_obj_set_style_text_font(l_err, ft_body, 0);
    lv_obj_set_style_text_color(l_err, lv_color_hex(0xFBBF24U), 0);
    lv_obj_set_width(l_err, inner_w);
    lv_obj_set_style_text_align(l_err, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(l_err, LV_LABEL_LONG_WRAP);

    if (epapp_path && epapp_path[0]) {
        lv_obj_t *l_path = lv_label_create(card);
        lv_label_set_text(l_path, epapp_path);
        lv_obj_set_style_text_font(l_path, ft_small, 0);
        lv_obj_set_style_text_color(l_path, lv_color_hex(0x94A3B8U), 0);
        lv_obj_set_width(l_path, inner_w);
        lv_obj_set_style_text_align(l_path, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(l_path, LV_LABEL_LONG_WRAP);
    }

    lv_obj_t *l_hint = lv_label_create(card);
    lv_label_set_text(l_hint, "请确认固件与商店应用版本一致\n按任意键返回...");
    lv_obj_set_style_text_font(l_hint, ft_small, 0);
    lv_obj_set_style_text_color(l_hint, lv_color_hex(0x94A3B8U), 0);
    lv_obj_set_width(l_hint, inner_w);
    lv_obj_set_style_text_align(l_hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(l_hint, LV_LABEL_LONG_WRAP);

    lv_timer_handler();
    bsp_disp_commit();

    hal_input_t inp;
    bool has_inp = (hal_input_init(&inp) == 0);
    if (has_inp) {
        hal_input_event_t ev;
        while (hal_input_next_event(&inp, &ev)) {
            /* Drain any buffered key release/press before the error banner */
        }
    }

    uint64_t t0 = bsp_timer_get_us64();
    while (!hal_freertos_stop_requested() && (bsp_timer_get_us64() - t0) < 2500000ULL) {
        if (has_inp) {
            hal_input_event_t ev;
            bool dismiss = false;
            while (hal_input_next_event(&inp, &ev)) {
                if (ev.pressed && !ev.repeat) {
                    dismiss = true;
                }
            }
            if (dismiss) break;
        }
        lv_timer_handler();
        vTaskDelay(pdMS_TO_TICKS(20));
    }

    if (has_inp) {
        hal_input_destroy(&inp);
    }
}
#endif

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

    if (id == EPASS_APP_NONE) return false;

    s_running = true;
    power_gov_boost_now();
    hal_freertos_reset_stop_flag();

    bool is_dyn = (id >= EPASS_APP_BUILTIN_COUNT && id != EPASS_APP_FIRSTBOOT_HW &&
                   (id - EPASS_APP_BUILTIN_COUNT) < s_dyn_count);
    const dyn_app_entry_t *dyn = is_dyn ? &s_dyn_apps[id - EPASS_APP_BUILTIN_COUNT] : NULL;
    const char *app_slug = (id == EPASS_APP_FIRSTBOOT_HW) ? "firstboot_hw"
                         : (is_dyn ? dyn->slug : s_builtin_apps[id].slug);

    printf("[apps] launching '%s' (%s) arg='%s' (ret_scr=%d)\n",
           app_slug, is_dyn ? "epapp" : "builtin", arg, (int)return_scr);

    key_rtos_mute(true);
    ui_status_bar_next_set_visible(false);
    screens_force_hide_for_app();
    bsp_disp_hwc_battery_set(false, 0, false, true, 0xFFFFFFFFUL);
#ifndef EPASS_BIGSCREEN_LITE
    mediaplayer_set_background_covered(&g_mediaplayer, true);
#endif
    bsp_disp_video_enable(false);
    bsp_disp_layer_enable(1, false);
    bsp_disp_commit();

#ifndef EPASS_BIGSCREEN_LITE
    /* If PRTS is mid-transition when launching any foreground app, abort the overlay
     * and reset PRTS back to IDLE so returning to playback never triggers PRTS_CONFLICT. */
    if (g_prts.state != PRTS_STATE_IDLE) {
        if (g_prts.overlay) {
            overlay_abort(g_prts.overlay);
        }
        pthread_mutex_lock(&g_prts.tick_lock);
        g_prts.stage_deadline_us = 0;
        g_prts.state = PRTS_STATE_IDLE;
        pthread_mutex_unlock(&g_prts.tick_lock);
    }
    bool stopped_bg_mp = false;
    if (is_dyn && dyn->needs_dma) {
        /* Suspend PRTS auto-switch & hold mediaplayer BEFORE releasing DMA so
         * prts_tm cannot fire operator switches or play_video(-5) while the
         * foreground app owns Cedrus VE / DEFE hardware video. */
        prts_hold_playback(&g_prts);
        mediaplayer_release_dma(&g_mediaplayer);
        ui_host_release_bg_dma();
        stopped_bg_mp = true;
    }
#endif

    lv_display_t *disp = lv_display_get_default();
    lv_obj_t *prev_scr = lv_screen_active();
    lv_obj_t *app_scr = lv_obj_create(NULL);
    lv_screen_load(app_scr);

    int rc = 0;
#ifdef EPASS_BIGSCREEN_LITE
    (void)is_dyn;
    (void)dyn;
    if (id == EPASS_APP_BAMBU_PANEL) {
        rc = app_bambu_panel_main();
    } else if (id == EPASS_APP_USB_CAST) {
        rc = app_usb_cast_main();
    } else if (id == EPASS_APP_SYSTEM_MAINTENANCE) {
        rc = app_system_maintenance_main();
    } else if (id == EPASS_APP_FIRSTBOOT_HW) {
        rc = app_firstboot_hw_main();
    } else {
        rc = -1;
    }
#else
    char *argv[2] = { (char *)app_slug, arg };
    if (id == EPASS_APP_QUICK_START) {
        rc = app_quick_start_main();
    } else if (id == EPASS_APP_SYSTEM_MAINTENANCE) {
        rc = app_system_maintenance_main();
    } else if (id == EPASS_APP_FIDO_KEY) {
        rc = app_fido_key_main();
    } else if (id == EPASS_APP_NFC_WALLET) {
        rc = app_nfc_wallet_main();
    } else if (id == EPASS_APP_FIRSTBOOT_HW) {
        rc = app_firstboot_hw_main();
    } else if (is_dyn) {
        char load_err[128] = {0};
        rc = epapp_run_file_ex(dyn->epapp_ff_path, 2, argv, load_err, sizeof(load_err));
        if (rc < 0 && load_err[0] != '\0') {
            show_epapp_load_error(app_scr, dyn->name, load_err, dyn->epapp_ff_path);
        }
    } else {
        rc = -1;
    }
#endif

    printf("[apps] '%s' exited rc=%d\n", app_slug, rc);

    ui_host_set_landscape(false);
    if (disp) {
        uint32_t sw = DISP_SAFE_WIDTH, sh = DISP_SAFE_HEIGHT;
        bsp_disp_get_safe_size(&sw, &sh);
        lv_display_set_resolution(disp, (int32_t)sw, (int32_t)sh);
    }
    if (prev_scr) lv_screen_load(prev_scr);
    if (app_scr) lv_obj_delete(app_scr);

    bool chain_next = (s_pending_id != EPASS_APP_NONE);
    bool pending_ceremony = false;
#ifndef EPASS_BIGSCREEN_LITE
    {
        extern bool ui_backend_has_pending_theme_launch_anim(void);
        pending_ceremony = ui_backend_has_pending_theme_launch_anim();
    }
    if (stopped_bg_mp) {
        ui_host_restore_bg_dma();
        if (g_prts.overlay) {
            overlay_abort(g_prts.overlay);
        }
        pthread_mutex_lock(&g_prts.tick_lock);
        g_prts.stage_deadline_us = 0;
        g_prts.state = PRTS_STATE_IDLE;
        pthread_mutex_unlock(&g_prts.tick_lock);
        atomic_store(&g_prts.suspended, 0);
        atomic_store(&g_prts.reload_suppressed, 0);
        mediaplayer_release(&g_mediaplayer);
        if (!chain_next && !pending_ceremony) {
            prts_request_set_operator(&g_prts, g_prts.operator_index);
        }
    }
    if (!chain_next) {
        if (pending_ceremony) {
            bsp_disp_video_enable(false);
        } else {
            mediaplayer_set_background_covered(&g_mediaplayer, return_scr == SCREEN_DISPLAYIMG);
            if (return_scr != SCREEN_DISPLAYIMG) {
                bsp_disp_video_enable(true);
            }
        }
    }
#else
    bsp_disp_video_enable(false);
    bsp_disp_video_release_scratch();
#endif
    bsp_disp_commit();
    s_running = false;
    if (!chain_next) {
        if (!pending_ceremony) {
            ui_status_bar_next_set_visible(true);
        }
        screens_restore_after_app(return_scr);
        if (pending_ceremony) {
            ui_status_bar_next_set_visible(true);
        }
        key_rtos_mute(false);
    }

    power_gov_notify_event();
    return true;
}

#endif /* !EPASS_HOST_TEST */
