#include "mpy_app_host.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef EPASS_ENABLE_MICROPYTHON

#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"

#include "bsp_lradc.h"
#include "bsp_timer.h"
#include "config.h"
#include "ff.h"
#include "icons.h"
#include "mpy_epass_hooks.h"
#include "port/micropython_embed.h"
#include "prts/prts.h"
#include "render/mediaplayer.h"
#include "ui_screens/ui_backend.h"
#include "ui_screens/ui_services.h"
#include "utils/cJSON.h"
#include "vfs_storage.h"

extern prts_t        g_prts;
extern mediaplayer_t g_mediaplayer;

typedef void (*mpy_stdout_sink_t)(void *ctx, const char *str, size_t len);
extern void mpy_set_stdout_sink(mpy_stdout_sink_t sink, void *ctx);

#define MPY_GC_HEAP_BYTES (256U * 1024U)

static mpy_app_entry_t   s_apps[MPY_MAX_APPS];
static int               s_app_count = 0;
static SemaphoreHandle_t s_vm_mtx = NULL;
static uint8_t          *s_gc_heap = NULL;
static bool              s_inited = false;

/* ---------- epass C module hook implementations ---------- */

static int hook_get_screen(void)
{
    return (int)ui_get_current_screen();
}

static void hook_set_screen(int scr_id)
{
    ui_schedule_screen_transition((curr_screen_t)scr_id);
}

static void hook_warning(const char *title, const char *desc, const char *icon, uint32_t color)
{
    ui_warning_custom((char *)(title ? title : ""),
                      (char *)(desc ? desc : ""),
                      (char *)(icon && icon[0] ? icon : UI_ICON_QUESTION),
                      color);
}

static void hook_force_dispimg(const char *path)
{
    ui_displayimg_force_dispimg(path);
}

static void hook_prts_status(int *state, int *count, int *index)
{
    if (state) *state = (int)g_prts.state;
    if (count) *count = g_prts.operator_count;
    if (index) *index = g_prts.operator_index;
}

static int hook_set_operator(int idx)
{
    if (idx < 0 || idx >= g_prts.operator_count) return -1;
    prts_request_set_operator(&g_prts, idx);
    return 0;
}

static int hook_get_operator_info(int idx, char *name, size_t name_sz,
                                  char *desc, size_t desc_sz, int *source)
{
    if (idx < 0 || idx >= g_prts.operator_count) return -1;
    const prts_operator_entry_t *op = g_prts.operators[idx];
    if (!op) return -1;
    if (name && name_sz) snprintf(name, name_sz, "%s", op->operator_name);
    if (desc && desc_sz) snprintf(desc, desc_sz, "%s", op->description);
    if (source) *source = (int)op->source;
    return 0;
}

static void hook_set_auto_switch_blocked(bool blocked)
{
    g_prts.is_auto_switch_blocked = blocked ? 1 : 0;
}

static int hook_get_brightness(void) { return (int)ui_backend_brightness_get(); }
static void hook_set_brightness(int level) { ui_backend_brightness_set(level); }

static void hook_get_video_path(char *out, size_t out_sz)
{
    if (out && out_sz) snprintf(out, out_sz, "%s", g_mediaplayer.video_path);
}

static int hook_play_video(const char *path)
{
    if (!path || !path[0]) return -1;
    return mediaplayer_play_video(&g_mediaplayer, path, false);
}

static uint32_t hook_uptime_ms(void)
{
    return (uint32_t)(bsp_timer_get_us64() / 1000ULL);
}

static void hook_sleep_ms(uint32_t ms)
{
    if (ms > 60000U) ms = 60000U;
    vTaskDelay(pdMS_TO_TICKS(ms));
}

static int hook_battery_raw(void)
{
    return bsp_gpadc_read_battery_raw();
}

static int hook_read_file(const char *path, char *buf, size_t max_len)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) return -1;
    size_t n = fread(buf, 1, max_len, fp);
    fclose(fp);
    return (int)n;
}

static int hook_write_file(const char *path, const char *data, size_t len)
{
    FILE *fp = fopen(path, "wb");
    if (!fp) return -1;
    size_t n = fwrite(data, 1, len, fp);
    fclose(fp);
    return (n == len) ? 0 : -1;
}

static const mpy_epass_hooks_t s_rtos_hooks = {
    .get_screen              = hook_get_screen,
    .set_screen              = hook_set_screen,
    .warning                 = hook_warning,
    .force_dispimg           = hook_force_dispimg,
    .prts_status             = hook_prts_status,
    .set_operator            = hook_set_operator,
    .get_operator_info       = hook_get_operator_info,
    .set_auto_switch_blocked = hook_set_auto_switch_blocked,
    .get_brightness          = hook_get_brightness,
    .set_brightness          = hook_set_brightness,
    .get_video_path          = hook_get_video_path,
    .play_video              = hook_play_video,
    .uptime_ms               = hook_uptime_ms,
    .sleep_ms                = hook_sleep_ms,
    .battery_raw             = hook_battery_raw,
    .read_file               = hook_read_file,
    .write_file              = hook_write_file,
};

/* ---------- Output capture ---------- */

typedef struct {
    char  *buf;
    size_t cap;
    size_t len;
} mpy_cap_t;

static void cap_sink(void *ctx, const char *s, size_t len)
{
    mpy_cap_t *c = (mpy_cap_t *)ctx;
    if (!c || !c->buf) {
        printf("%.*s", (int)len, s);
        return;
    }
    if (c->len + 1U >= c->cap) return;
    size_t room = c->cap - 1U - c->len;
    size_t n = (len < room) ? len : room;
    memcpy(c->buf + c->len, s, n);
    c->len += n;
    c->buf[c->len] = '\0';
}

/* ---------- Core execution ---------- */

static int exec_source_locked(const char *src, const uint8_t *mpy_bytes, size_t mpy_len,
                              char *out_buf, size_t out_sz)
{
    if (!s_gc_heap) {
        s_gc_heap = (uint8_t *)malloc(MPY_GC_HEAP_BYTES);
        if (!s_gc_heap) return -1;
    }

    mpy_cap_t cap = { out_buf, out_sz, 0 };
    if (out_buf && out_sz) out_buf[0] = '\0';

    mpy_set_stdout_sink(out_buf ? cap_sink : NULL, out_buf ? &cap : NULL);

    int stack_dummy;
    mp_embed_init(s_gc_heap, MPY_GC_HEAP_BYTES, &stack_dummy);
    if (mpy_bytes && mpy_len > 0U) {
        mp_embed_exec_mpy(mpy_bytes, mpy_len);
    } else if (src) {
        mp_embed_exec_str(src);
    }
    mp_embed_deinit();

    mpy_set_stdout_sink(NULL, NULL);
    return 0;
}

int mpy_app_host_eval(const char *code, char *out_buf, size_t out_sz)
{
    if (!code) return -1;
    if (!s_inited) mpy_app_host_init();
    xSemaphoreTake(s_vm_mtx, portMAX_DELAY);
    int rc = exec_source_locked(code, NULL, 0, out_buf, out_sz);
    xSemaphoreGive(s_vm_mtx);
    return rc;
}

int mpy_app_host_run_file(const char *path, char *out_buf, size_t out_sz)
{
    if (!path) return -1;
    if (!s_inited) mpy_app_host_init();

    FILE *fp = fopen(path, "rb");
    if (!fp) {
        if (out_buf && out_sz) snprintf(out_buf, out_sz, "Cannot open %s\n", path);
        return -1;
    }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz <= 0 || sz > 256 * 1024) {
        fclose(fp);
        if (out_buf && out_sz) snprintf(out_buf, out_sz, "Invalid script size: %ld\n", sz);
        return -1;
    }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz + 1U);
    if (!buf) {
        fclose(fp);
        return -1;
    }
    size_t nr = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    buf[nr] = '\0';

    const char *dot = strrchr(path, '.');
    bool is_mpy = (dot && strcmp(dot, ".mpy") == 0);

    xSemaphoreTake(s_vm_mtx, portMAX_DELAY);
    int rc = is_mpy ? exec_source_locked(NULL, buf, nr, out_buf, out_sz)
                    : exec_source_locked((const char *)buf, NULL, 0, out_buf, out_sz);
    xSemaphoreGive(s_vm_mtx);
    free(buf);
    return rc;
}

/* ---------- Async launcher task for SCREEN_APPLIST ---------- */

static void app_launch_task(void *arg)
{
    int idx = (int)(intptr_t)arg;
    if (idx >= 0 && idx < s_app_count) {
        s_apps[idx].running = true;
        char out[512];
        if (s_apps[idx].builtin_src) {
            (void)mpy_app_host_eval(s_apps[idx].builtin_src, out, sizeof(out));
        } else if (s_apps[idx].script_path[0]) {
            (void)mpy_app_host_run_file(s_apps[idx].script_path, out, sizeof(out));
        }
        s_apps[idx].running = false;
    }
    vTaskDelete(NULL);
}

int mpy_app_host_launch(int idx)
{
    if (idx < 0 || idx >= s_app_count) return -1;
    if (s_apps[idx].running) {
        ui_warning(UI_WARNING_APP_ALREADY_RUNNING);
        return -1;
    }
    BaseType_t rc = xTaskCreate(app_launch_task, "mpy_app", 8192, (void *)(intptr_t)idx, 4, NULL);
    return (rc == pdPASS) ? 0 : -1;
}

/* ---------- App discovery ---------- */

static void scan_apps_dir(const char *ff_dir, const char *posix_dir, bool from_sd)
{
    DIR dir;
    if (f_opendir(&dir, ff_dir) != FR_OK) return;
    FILINFO fno;
    while (s_app_count < MPY_MAX_APPS && f_readdir(&dir, &fno) == FR_OK && fno.fname[0] != '\0') {
        if (fno.fname[0] == '.') continue;
        if (fno.fattrib & AM_DIR) {
            /* Subdirectory with app.json or main.py */
            char cfg_path[256];
            snprintf(cfg_path, sizeof(cfg_path), "%s/%s/app.json", posix_dir, fno.fname);
            char main_py[256];
            snprintf(main_py, sizeof(main_py), "%s/%s/main.py", posix_dir, fno.fname);
            mpy_app_entry_t *e = &s_apps[s_app_count];
            memset(e, 0, sizeof(*e));
            snprintf(e->name, sizeof(e->name), "%s", fno.fname);
            snprintf(e->desc, sizeof(e->desc), "MicroPython 应用");
            snprintf(e->icon_path, sizeof(e->icon_path), "%s", PRTS_DEFAULT_ICON_PATH);
            snprintf(e->script_path, sizeof(e->script_path), "%s", main_py);
            e->from_sd = from_sd;

            FILE *cf = fopen(cfg_path, "rb");
            if (cf) {
                char jbuf[1024];
                size_t jn = fread(jbuf, 1, sizeof(jbuf) - 1U, cf);
                fclose(cf);
                jbuf[jn] = '\0';
                cJSON *root = cJSON_Parse(jbuf);
                if (root) {
                    cJSON *jn_it = cJSON_GetObjectItem(root, "name");
                    cJSON *jd_it = cJSON_GetObjectItem(root, "description");
                    cJSON *je_it = cJSON_GetObjectItem(root, "executable");
                    if (cJSON_IsString(jn_it) && jn_it->valuestring[0]) {
                        snprintf(e->name, sizeof(e->name), "%s", jn_it->valuestring);
                    }
                    if (cJSON_IsString(jd_it) && jd_it->valuestring[0]) {
                        snprintf(e->desc, sizeof(e->desc), "%s", jd_it->valuestring);
                    }
                    if (cJSON_IsString(je_it) && je_it->valuestring[0]) {
                        snprintf(e->script_path, sizeof(e->script_path), "%s/%s/%s",
                                 posix_dir, fno.fname, je_it->valuestring);
                    }
                    cJSON_Delete(root);
                }
                s_app_count++;
            } else {
                FILE *mf = fopen(main_py, "rb");
                if (mf) {
                    fclose(mf);
                    s_app_count++;
                }
            }
        } else {
            const char *dot = strrchr(fno.fname, '.');
            if (dot && (strcmp(dot, ".py") == 0 || strcmp(dot, ".mpy") == 0)) {
                mpy_app_entry_t *e = &s_apps[s_app_count++];
                memset(e, 0, sizeof(*e));
                snprintf(e->name, sizeof(e->name), "%s", fno.fname);
                snprintf(e->desc, sizeof(e->desc), "MicroPython 脚本");
                snprintf(e->icon_path, sizeof(e->icon_path), "%s", PRTS_DEFAULT_ICON_PATH);
                snprintf(e->script_path, sizeof(e->script_path), "%s/%s", posix_dir, fno.fname);
                e->from_sd = from_sd;
            }
        }
    }
    f_closedir(&dir);
}

void mpy_app_host_rescan(void)
{
    s_app_count = 0;

    vfs_status_t st;
    vfs_storage_get_status(&st);
    if (st.sd_mounted) {
        scan_apps_dir("0:/apps", "/sd/apps", true);
        scan_apps_dir("0:/app",  "/sd/app",  true);
    }
    if (st.nand_mounted) {
        scan_apps_dir("1:/apps", "/mnt/epass-data/apps", false);
        scan_apps_dir("1:/app",  "/mnt/epass-data/app",  false);
    }
}

void mpy_app_host_init(void)
{
    if (s_inited) return;
    s_vm_mtx = xSemaphoreCreateMutex();
    mpy_epass_set_hooks(&s_rtos_hooks);
    mpy_app_host_rescan();
    s_inited = true;
    printf("[mpy] MicroPython v1.24 embed ready (apps=%d)\n", s_app_count);
}

int mpy_app_host_count(void) { return s_app_count; }

const mpy_app_entry_t *mpy_app_host_get(int idx)
{
    if (idx < 0 || idx >= s_app_count) return NULL;
    return &s_apps[idx];
}

#else /* !EPASS_ENABLE_MICROPYTHON */

void mpy_app_host_init(void) {}
void mpy_app_host_rescan(void) {}
int  mpy_app_host_count(void) { return 0; }
const mpy_app_entry_t *mpy_app_host_get(int idx) { (void)idx; return NULL; }
int  mpy_app_host_launch(int idx) { (void)idx; return -1; }

int mpy_app_host_eval(const char *code, char *out_buf, size_t out_sz)
{
    (void)code;
    if (out_buf && out_sz) snprintf(out_buf, out_sz, "MicroPython disabled in this build\n");
    return -1;
}

int mpy_app_host_run_file(const char *path, char *out_buf, size_t out_sz)
{
    (void)path;
    if (out_buf && out_sz) snprintf(out_buf, out_sz, "MicroPython disabled in this build\n");
    return -1;
}

#endif /* EPASS_ENABLE_MICROPYTHON */
