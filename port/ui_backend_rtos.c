#include <ctype.h>
#include <malloc.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

#include "bsp_ccu.h"
#include "bsp_disp.h"
#include "bsp_dma_pool.h"
#include "bsp_i2c.h"
#include "bsp_lradc.h"
#include "bsp_pwm.h"
#include "bsp_timer.h"
#include "bsp_wdt.h"
#include "cli_shell.h"
#include "config.h"
#include "driver/key_enc_evdev.h"
#include "ff.h"
#include "mpy_app_host.h"
#include "epass_apps/epass_apps_rtos.h"
#include "net_service.h"
#include "prts/prts.h"
#include "soft_clock.h"
#include "syscfg.h"
#include "ui_enums.h"
#include "ui_screens/displayimg_backend.h"
#include "ui_screens/screen_manager.h"
#include "ui_screens/shell_backend.h"
#include "ui_screens/sysinfo_backend.h"
#include "ui_screens/ui_backend.h"
#include "ui_screens/ui_services.h"
#include "usb_service.h"
#include "utils/misc.h"
#include "utils/settings.h"
#include "utils/theme.h"
#include "vfs_storage.h"

extern prts_t g_prts;
extern settings_t g_settings;
static prts_t *s_prts = NULL;

#define CTRL_BIT_LOWBAT     (1U << 0)
#define CTRL_BIT_NO_INTRO   (1U << 1)
#define CTRL_BIT_NO_OVERLAY (1U << 2)

extern uint8_t __heap_start__;

static syscfg_data_t *cfg_ptr(void)
{
    static syscfg_data_t s_fallback;
    static bool s_inited = false;
    syscfg_data_t *p = vfs_get_syscfg();
    if (p) {
        return p;
    }
    if (!s_inited) {
        syscfg_defaults(&s_fallback);
        s_inited = true;
    }
    return &s_fallback;
}

static void save_cfg_best_effort(void)
{
    (void)vfs_save_syscfg();
}

void ui_backend_init(void *prts, void *apps)
{
    s_prts = prts ? (prts_t *)prts : &g_prts;
    (void)apps;
    displayimg_backend_init();
    bsp_pwm0_set_brightness_level(ui_backend_brightness_get());
}

const char *ui_backend_version(void)
{
    return "FreeRTOS-v1.0";
}

/* ---- Brightness (1..9) ---- */
int32_t ui_backend_brightness_get(void)
{
    int32_t b = cfg_ptr()->brightness;
    if (b < 1) b = 1;
    if (b > 9) b = 9;
    return b;
}

void ui_backend_brightness_set(int32_t value)
{
    if (value < 1) value = 1;
    if (value > 9) value = 9;
    cfg_ptr()->brightness = value;
    bsp_pwm0_set_brightness_level((int)value);
    save_cfg_best_effort();
}

/* ---- RAM / Storage / Sysinfo ---- */
static void compute_ram_bytes(size_t *used_out, size_t *total_out)
{
    struct mallinfo mi = mallinfo();
    size_t static_img = (size_t)((uintptr_t)&__heap_start__ - 0x80008000UL);
    size_t heap_used  = (mi.uordblks > 0) ? (size_t)mi.uordblks : 0U;
    size_t dma_used   = bsp_dma_pool_used();
    size_t total      = 64U * 1024U * 1024U;
    size_t used       = static_img + heap_used + dma_used;
    if (used > total) used = total;
    *used_out  = used;
    *total_out = total;
}

const char *get_var_epass_version(void)
{
    return ui_backend_version();
}

const char *get_var_ram_label(void)
{
    static char buf[32];
    size_t used = 0, total = 0;
    compute_ram_bytes(&used, &total);
    uint32_t used_tenths  = (uint32_t)((used * 10ULL) / (1024ULL * 1024ULL));
    uint32_t total_tenths = (uint32_t)((total * 10ULL) / (1024ULL * 1024ULL));
    snprintf(buf, sizeof(buf), "%lu.%luMB/%lu.%luMB",
             (unsigned long)(used_tenths / 10U), (unsigned long)(used_tenths % 10U),
             (unsigned long)(total_tenths / 10U), (unsigned long)(total_tenths % 10U));
    return buf;
}

int32_t get_var_ram_percent(void)
{
    size_t used = 0, total = 0;
    compute_ram_bytes(&used, &total);
    if (total == 0U) return 0;
    return (int32_t)((used * 100ULL) / total);
}

const char *get_var_sd_label(void)
{
    static char buf[40];
    vfs_status_t st;
    vfs_storage_get_status(&st);
    if (st.sd_mounted && st.sd_total_kib > 0U) {
        uint32_t used_kib = st.sd_total_kib - st.sd_free_kib;
        snprintf(buf, sizeof(buf), "%luMB/%luMB",
                 (unsigned long)(used_kib / 1024U),
                 (unsigned long)(st.sd_total_kib / 1024U));
        return buf;
    }
    if (st.nand_mounted && st.nand_total_kib > 0U) {
        uint32_t used_kib = st.nand_total_kib - st.nand_free_kib;
        snprintf(buf, sizeof(buf), "NAND %lu/%luMB",
                 (unsigned long)(used_kib / 1024U),
                 (unsigned long)(st.nand_total_kib / 1024U));
        return buf;
    }
    return "TF卡未插入";
}

int32_t get_var_sd_percent(void)
{
    vfs_status_t st;
    vfs_storage_get_status(&st);
    if (st.sd_mounted && st.sd_total_kib > 0U) {
        return (int32_t)(((st.sd_total_kib - st.sd_free_kib) * 100ULL) / st.sd_total_kib);
    }
    if (st.nand_mounted && st.nand_total_kib > 0U) {
        return (int32_t)(((st.nand_total_kib - st.nand_free_kib) * 100ULL) / st.nand_total_kib);
    }
    return 0;
}

const char *get_var_rootfs_label(void)
{
    return "ROMFS 5.8MB";
}

int32_t get_var_rootfs_percent(void)
{
    return 100;
}

const char *get_var_os_detail(void)      { return "FreeRTOS 11.3.3"; }
const char *get_var_soc_detail(void)     { return "Allwinner F1C200s"; }
const char *get_var_ram_detail(void)     { return "64.0MB DDR1"; }
const char *get_var_ip_detail(void)
{
    static char buf[40];
    net_status_t ns;
    net_service_get_status(&ns);
    if (ns.active) {
        snprintf(buf, sizeof(buf), "%s (RNDIS)", ns.ip_str);
        return buf;
    }
    snprintf(buf, sizeof(buf), "USB:%s%s",
             usb_service_mode_name(usb_service_get_mode()),
             usb_service_is_configured() ? " (已连接)" : "");
    return buf;
}
const char *get_var_codename_detail(void){ return APP_SUBCODENAME; }

const char *get_var_ker_detail(void)
{
    static char buf[40];
    snprintf(buf, sizeof(buf), "ARM926 @ %lu MHz",
             (unsigned long)(bsp_ccu_get_cpu_hz() / 1000000UL));
    return buf;
}

const char *get_var_board_detail(void)
{
    static char buf[40];
    static const char *revs[] = { "v0.2", "v0.3", "v0.5", "v0.6" };
    static const char *scrs[] = { "laowu", "hsd", "boe" };
    syscfg_data_t *c = cfg_ptr();
    uint32_t r = (c->board_rev < 4U) ? c->board_rev : 2U;
    uint32_t s = (c->screen_type < 3U) ? c->screen_type : 0U;
    snprintf(buf, sizeof(buf), "ArkEPass %s (%s)", revs[r], scrs[s]);
    return buf;
}

const char *get_var_uptime_detail(void)
{
    static char buf[32];
    uint32_t sec = (uint32_t)(bsp_timer_get_us64() / 1000000ULL);
    uint32_t min = sec / 60U;
    uint32_t hr  = min / 60U;
    if (hr > 0U) {
        snprintf(buf, sizeof(buf), "%luh %02lum",
                 (unsigned long)hr, (unsigned long)(min % 60U));
    } else if (min > 0U) {
        snprintf(buf, sizeof(buf), "%lum %02lus",
                 (unsigned long)min, (unsigned long)(sec % 60U));
    } else {
        snprintf(buf, sizeof(buf), "%lus", (unsigned long)sec);
    }
    return buf;
}

const char *get_var_sysinfo(void)
{
    static char buf[512];
    bsp_battery_info_t bi;
    bsp_battery_read(&bi);
    char hm[16];
    soft_clock_format_hm(hm, sizeof(hm));
    syscfg_data_t *c = cfg_ptr();
    snprintf(buf, sizeof(buf),
             "Rhodes Island ArkEPass (FreeRTOS)\n"
             "CodeName: %s\n"
             "OS: %s (%s)\n"
             "Board: %s\n"
             "Display: %dx%d @ %lu Hz\n"
             "RAM: %s (DMA %u/%u KB)\n"
             "Storage: %s\n"
             "Battery: %lu mV (%d%%%s)\n"
             "Clock: %s | BootStyle: %u | Up: %s",
             APP_SUBCODENAME,
             get_var_os_detail(), get_var_ker_detail(),
             get_var_board_detail(),
             UI_WIDTH, UI_HEIGHT,
             (unsigned long)(bsp_disp_get_vsync_count() > 0U ? 67U : 0U),
             get_var_ram_label(),
             (unsigned)(bsp_dma_pool_used() / 1024U),
             (unsigned)(bsp_dma_pool_total() / 1024U),
             get_var_sd_label(),
             (unsigned long)bi.voltage_mv, bi.percent,
             bi.charging ? " CHRG" : "",
             hm, (unsigned)(c ? c->boot_style : 0U),
             get_var_uptime_detail());
    return buf;
}

int32_t     ui_backend_ram_percent(void) { return get_var_ram_percent(); }
int32_t     ui_backend_sd_percent(void)  { return get_var_sd_percent(); }
const char *ui_backend_ram_label(void)   { return get_var_ram_label(); }
const char *ui_backend_sd_label(void)    { return get_var_sd_label(); }
const char *ui_backend_sysinfo_text(void){ return get_var_sysinfo(); }

/* ---- Dispimg (scans SD:/dispimg when available, fallback empty warning) ---- */
static char s_dispimg_list[32][128];
static int  s_dispimg_count = 0;
static int  s_dispimg_idx = 0;
static char s_dispimg_forced[128];

static bool has_img_ext(const char *name)
{
    const char *dot = strrchr(name, '.');
    if (!dot) return false;
    return (strcasecmp(dot, ".png") == 0 ||
            strcasecmp(dot, ".jpg") == 0 ||
            strcasecmp(dot, ".jpeg") == 0 ||
            strcasecmp(dot, ".bmp") == 0 ||
            strcasecmp(dot, ".gif") == 0);
}

void displayimg_backend_init(void)
{
    displayimg_backend_request_refresh();
}

void displayimg_backend_tick(void) {}

void displayimg_backend_request_refresh(void)
{
    s_dispimg_count = 0;
    s_dispimg_idx = 0;
    s_dispimg_forced[0] = '\0';

    vfs_status_t st;
    vfs_storage_get_status(&st);
    const char *dirs[2] = { "0:/dispimg", "1:/dispimg" };
    const char *vpref[2] = { "A:/sd/dispimg", "A:/mnt/epass-data/dispimg" };
    for (int d = 0; d < 2; d++) {
        if ((d == 0 && !st.sd_mounted) || (d == 1 && !st.nand_mounted)) {
            continue;
        }
        DIR dir;
        if (f_opendir(&dir, dirs[d]) != FR_OK) {
            continue;
        }
        FILINFO fno;
        while (s_dispimg_count < 32 && f_readdir(&dir, &fno) == FR_OK && fno.fname[0] != '\0') {
            if ((fno.fattrib & AM_DIR) || !has_img_ext(fno.fname)) {
                continue;
            }
            snprintf(s_dispimg_list[s_dispimg_count], sizeof(s_dispimg_list[0]),
                     "%s/%.96s", vpref[d], fno.fname);
            s_dispimg_count++;
        }
        f_closedir(&dir);
        if (s_dispimg_count > 0) {
            break;
        }
    }
}

void displayimg_backend_force_path(const char *path)
{
    if (!path || !path[0]) {
        return;
    }
    if (path[0] == 'A' && path[1] == ':') {
        snprintf(s_dispimg_forced, sizeof(s_dispimg_forced), "%s", path);
    } else {
        snprintf(s_dispimg_forced, sizeof(s_dispimg_forced), "A:%s", path);
    }
}

const char *get_var_displayimg_size_lbl(void)
{
    static char buf[24];
    if (s_dispimg_forced[0]) return "1/1";
    if (s_dispimg_count == 0) return "0/0";
    snprintf(buf, sizeof(buf), "%d/%d", s_dispimg_idx + 1, s_dispimg_count);
    return buf;
}

bool get_var_dispimg_hide_warning(void)
{
    return (s_dispimg_forced[0] != '\0') || (s_dispimg_count > 0);
}

const char *get_var_dispimg_path(void)
{
    if (s_dispimg_forced[0]) return s_dispimg_forced;
    if (s_dispimg_count == 0) return "ERROR";
    return s_dispimg_list[s_dispimg_idx];
}

void ui_displayimg_key_event(uint32_t key)
{
    if (s_dispimg_count <= 0) return;
    s_dispimg_forced[0] = '\0';
    if (key == LV_KEY_LEFT) {
        s_dispimg_idx = (s_dispimg_idx - 1 + s_dispimg_count) % s_dispimg_count;
    } else if (key == LV_KEY_RIGHT) {
        s_dispimg_idx = (s_dispimg_idx + 1) % s_dispimg_count;
    }
}

const char *ui_backend_dispimg_size(void)        { return get_var_displayimg_size_lbl(); }
bool        ui_backend_dispimg_has_warning(void) { return !get_var_dispimg_hide_warning(); }
const char *ui_backend_dispimg_path(void)        { return get_var_dispimg_path(); }

bool ui_backend_dispimg_is_gif(void)
{
    const char *p = get_var_dispimg_path();
    const char *dot = p ? strrchr(p, '.') : NULL;
    return dot && strcasecmp(dot, ".gif") == 0;
}

void ui_backend_displayimg_key(uint32_t key)
{
    ui_displayimg_key_event(key);
}

/* ---- Settings ---- */
int  ui_backend_sw_mode_get(void)      { return (int)cfg_ptr()->switch_mode; }
void ui_backend_sw_mode_set(int v)
{
    cfg_ptr()->switch_mode = (uint32_t)v;
    settings_lock(&g_settings);
    g_settings.switch_mode = (sw_mode_t)v;
    settings_unlock(&g_settings);
    save_cfg_best_effort();
}
int  ui_backend_sw_interval_get(void)  { return (int)cfg_ptr()->switch_interval; }
void ui_backend_sw_interval_set(int v)
{
    cfg_ptr()->switch_interval = (uint32_t)v;
    settings_lock(&g_settings);
    g_settings.switch_interval = (sw_interval_t)v;
    settings_unlock(&g_settings);
    save_cfg_best_effort();
}
int  ui_backend_usb_mode_get(void)     { return (int)cfg_ptr()->usb_mode; }
void ui_backend_usb_mode_set(int v)
{
    if (v < 0 || v > 4) {
        v = USB_SVC_MODE_MTP;
    }
    cfg_ptr()->usb_mode = (uint32_t)v;
    settings_lock(&g_settings);
    g_settings.usb_mode = (usb_mode_t)v;
    settings_unlock(&g_settings);
    save_cfg_best_effort();
    (void)usb_service_set_mode((usb_svc_mode_t)v);
}
int  ui_backend_theme_get(void)        { return (int)app_theme_get_active_index(); }
void ui_backend_theme_set(int id)      { (void)app_theme_set_active_index((uint32_t)id); }
const char *ui_backend_theme_options(void) { return app_theme_get_options(); }

bool ui_backend_lowbat_trip_get(void)  { return (cfg_ptr()->ctrl_word & CTRL_BIT_LOWBAT) != 0U; }
void ui_backend_lowbat_trip_set(bool v)
{
    if (v) cfg_ptr()->ctrl_word |= CTRL_BIT_LOWBAT;
    else   cfg_ptr()->ctrl_word &= ~CTRL_BIT_LOWBAT;
    settings_lock(&g_settings);
    g_settings.ctrl_word.lowbat_trip = v ? 1U : 0U;
    settings_unlock(&g_settings);
    save_cfg_best_effort();
}

bool ui_backend_no_intro_get(void)     { return (cfg_ptr()->ctrl_word & CTRL_BIT_NO_INTRO) != 0U; }
void ui_backend_no_intro_set(bool v)
{
    if (v) cfg_ptr()->ctrl_word |= CTRL_BIT_NO_INTRO;
    else   cfg_ptr()->ctrl_word &= ~CTRL_BIT_NO_INTRO;
    settings_lock(&g_settings);
    g_settings.ctrl_word.no_intro_block = v ? 1U : 0U;
    settings_unlock(&g_settings);
    save_cfg_best_effort();
}

bool ui_backend_no_overlay_get(void)   { return (cfg_ptr()->ctrl_word & CTRL_BIT_NO_OVERLAY) != 0U; }
void ui_backend_no_overlay_set(bool v)
{
    if (v) cfg_ptr()->ctrl_word |= CTRL_BIT_NO_OVERLAY;
    else   cfg_ptr()->ctrl_word &= ~CTRL_BIT_NO_OVERLAY;
    settings_lock(&g_settings);
    g_settings.ctrl_word.no_overlay_block = v ? 1U : 0U;
    settings_unlock(&g_settings);
    save_cfg_best_effort();
}

/* ---- Operator List (backed by g_prts) ---- */
int ui_backend_oplist_count(void)
{
    prts_t *prts = s_prts ? s_prts : &g_prts;
    return prts->operator_count;
}

bool ui_backend_oplist_get(int idx, ui_op_entry_t *out)
{
    prts_t *prts = s_prts ? s_prts : &g_prts;
    if (!out || idx < 0 || idx >= prts->operator_count) {
        return false;
    }
    const prts_operator_entry_t *op = &prts->operators[idx];
    out->name = op->operator_name;
    out->desc = op->description;
    if (op->icon_path[0] != '\0') {
        static char lv_icon_paths[4][144];
        static int ring = 0;
        ring = (ring + 1) & 3;
        set_lvgl_path(lv_icon_paths[ring], sizeof(lv_icon_paths[ring]), op->icon_path);
        out->logo_path = lv_icon_paths[ring];
    } else {
        out->logo_path = PRTS_DEFAULT_ICON_PATH;
    }
    out->sd = (op->source == PRTS_SOURCE_SD);
    switch (op->disp_type) {
        case DISPLAY_720_1280: out->res = "720"; break;
        case DISPLAY_480_854:  out->res = "480"; break;
        default:               out->res = "360"; break;
    }
    return true;
}

int ui_backend_oplist_current(void)
{
    prts_t *prts = s_prts ? s_prts : &g_prts;
    return prts->operator_index;
}

void ui_backend_oplist_select(int idx)
{
    prts_t *prts = s_prts ? s_prts : &g_prts;
    if (idx >= 0 && idx < prts->operator_count) {
        prts_request_set_operator(prts, idx);
    }
    screen_show(SCREEN_SPINNER);
}

void ui_backend_oplist_refresh(void)
{
    prts_t *prts = s_prts ? s_prts : &g_prts;
    vfs_status_t vst;
    vfs_storage_get_status(&vst);
    (void)prts_reload_catalog(prts, vst.sd_mounted, false);
    screens_rebuild(SCREEN_OPLIST);
}

/* ---- App List (5 Native C Apps + MicroPython v1.24 /apps scanner) ---- */
int ui_backend_applist_count(void)
{
    return epass_apps_native_count() + mpy_app_host_count();
}

bool ui_backend_applist_get(int idx, ui_app_entry_t *out)
{
    if (!out || idx < 0) {
        return false;
    }
    int native_n = epass_apps_native_count();
    if (idx < native_n) {
        epass_app_meta_t m;
        if (!epass_apps_get_meta(idx, &m)) {
            return false;
        }
        out->name      = m.name;
        out->desc      = m.desc;
        out->logo_path = m.icon_lvgl_path;
        out->sd        = false;
        out->state     = UI_APP_FG;
        return true;
    }
    const mpy_app_entry_t *e = mpy_app_host_get(idx - native_n);
    if (!e) {
        return false;
    }
    out->name      = e->name;
    out->desc      = e->desc;
    out->logo_path = e->icon_path[0] ? e->icon_path : PRTS_DEFAULT_ICON_PATH;
    out->sd        = e->from_sd;
    out->state     = e->running ? (e->is_bg ? UI_APP_BG : UI_APP_FG) : UI_APP_STOPPED;
    return true;
}

void ui_backend_applist_select(int idx)
{
    int native_n = epass_apps_native_count();
    if (idx >= 0 && idx < native_n) {
        (void)epass_apps_request_launch((epass_app_id_t)idx, NULL);
        return;
    }
    (void)mpy_app_host_launch(idx - native_n);
}

void ui_backend_reload_applist(void)
{
    mpy_app_host_rescan();
    screens_rebuild(SCREEN_APPLIST);
}

/* ---- Sysinfo2 Network & Shell Transcript ---- */
const char *ui_backend_network_info(void)
{
    static char buf[256];
    net_service_format_summary(buf, sizeof(buf));
    return buf;
}
void ui_backend_network_refresh(void) {}
const char *ui_backend_log_tail(void)
{
    return get_var_sysinfo();
}
void ui_backend_log_refresh(void) {}

/* ---- RTOS Shell Backend ---- */
static bool s_shell_running = false;
static bool s_shell_dirty = false;
static char s_transcript[2048];
static size_t s_transcript_len = 0;

static void transcript_appendf(const char *fmt, ...)
{
    if (s_transcript_len >= sizeof(s_transcript) - 128U) {
        /* Shift half out to make room */
        size_t keep = s_transcript_len / 2U;
        memmove(s_transcript, s_transcript + (s_transcript_len - keep), keep);
        s_transcript_len = keep;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(s_transcript + s_transcript_len,
                      sizeof(s_transcript) - s_transcript_len, fmt, ap);
    va_end(ap);
    if (n > 0) {
        size_t added = (size_t)n;
        if (s_transcript_len + added >= sizeof(s_transcript)) {
            s_transcript_len = sizeof(s_transcript) - 1U;
        } else {
            s_transcript_len += added;
        }
    }
    s_transcript[s_transcript_len] = '\0';
    s_shell_dirty = true;
}

static const shell_quick_cmd_t s_quick_cmds[] = {
    { "系统", "info" },
    { "USB",  "usb status" },
    { "网络", "net" },
    { "MPy",  "mpy demo" },
    { "存储", "df" },
    { "视频", "prts status" },
    { "清屏", "clear" },
    { "重启", "reboot" },
};

void shell_backend_init(void)
{
    s_transcript[0] = '\0';
    s_transcript_len = 0;
}

void shell_backend_shutdown(void)
{
    s_shell_running = false;
}

void shell_backend_start(void)
{
    s_shell_running = true;
    if (s_transcript_len == 0U) {
        transcript_appendf("ArkEPass FreeRTOS Console\n%s | %s\n",
                           get_var_board_detail(), get_var_ker_detail());
    }
}

void shell_backend_stop(void)
{
    s_shell_running = false;
}

static void shell_cli_out_cb(const char *s, void *ctx)
{
    (void)ctx;
    if (s) {
        transcript_appendf("%s", s);
    }
}

bool shell_backend_running(void)      { return s_shell_running; }
bool shell_backend_has_keyboard(void) { return bsp_cardkb_probe(); }

bool shell_backend_pump(void)
{
    bool d = s_shell_dirty;
    s_shell_dirty = false;
    return d;
}

const char *shell_backend_transcript(void)
{
    return s_transcript;
}

void shell_backend_clear(void)
{
    s_transcript[0] = '\0';
    s_transcript_len = 0;
    s_shell_dirty = true;
}

void shell_backend_restart(void)
{
    shell_backend_clear();
    shell_backend_start();
}

void shell_backend_send_command(const char *command)
{
    if (!command) return;
    transcript_appendf("$ %s\n", command);
    if (strcmp(command, "clear") == 0) {
        shell_backend_clear();
        return;
    }
    cli_shell_process_line(command, shell_cli_out_cb, NULL);
}

bool shell_backend_feed_key(const key_enc_evdev_event_t *event)
{
    (void)event;
    return false;
}

int shell_backend_quick_count(void)
{
    return (int)(sizeof(s_quick_cmds) / sizeof(s_quick_cmds[0]));
}

const shell_quick_cmd_t *shell_backend_quick_cmd(int idx)
{
    if (idx < 0 || idx >= shell_backend_quick_count()) return NULL;
    return &s_quick_cmds[idx];
}

void shell_backend_net_collect(char *mode_out, size_t mode_sz,
                               char *status_out, size_t status_sz,
                               char *detail_out, size_t detail_sz)
{
    usb_svc_mode_t m = usb_service_get_mode();
    net_status_t ns;
    net_service_get_status(&ns);
    if (mode_out && mode_sz) {
        snprintf(mode_out, mode_sz, "USB 模式: %s%s",
                 usb_service_mode_name(m),
                 usb_service_is_configured() ? " (已枚举)" : " (未连接)");
    }
    if (status_out && status_sz) {
        if (ns.active) {
            snprintf(status_out, status_sz, "网络状态: 在线 %s (Telnet:23 / HTTP:80)", ns.ip_str);
        } else {
            snprintf(status_out, status_sz, "网络状态: 未启用 RNDIS");
        }
    }
    if (detail_out && detail_sz) {
        snprintf(detail_out, detail_sz, "%s", ui_backend_network_info());
    }
}

void shell_backend_net_set_usb_mode(int usb_mode)
{
    ui_backend_usb_mode_set(usb_mode);
}
