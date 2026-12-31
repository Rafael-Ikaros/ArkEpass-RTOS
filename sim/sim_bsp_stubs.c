#define _GNU_SOURCE
#include "bsp_ccu.h"
#include "bsp_dma_pool.h"
#include "bsp_i2c.h"
#include "bsp_lradc.h"
#include "bsp_mmc.h"
#include "bsp_pwm.h"
#include "bsp_spinand.h"
#include "bsp_timer.h"
#include "bsp_wdt.h"
#include "epass_apps_rtos.h"
#include "mpy_app_host.h"
#include "net_service.h"
#include "ota_updater.h"
#include "plat_soc.h"
#include "power_gov.h"
#include "screenshot_rtos.h"
#include "sim_internal.h"
#include "syscfg.h"
#include "ui/ui_theme.h"
#include "ui_host.h"
#include "ui_screens/ui_backend.h"
#include "usb_service.h"
#include "wifi/wifi_sta.h"

#include <ctype.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* ---- Global Quit State ---- */
static atomic_bool s_quit_req = false;

void sim_request_quit(void) { atomic_store(&s_quit_req, true); }
bool sim_should_quit(void)  { return atomic_load(&s_quit_req); }

/* ---- Timer ---- */
static uint64_t s_boot_us = 0ULL;

static uint64_t raw_mono_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)ts.tv_nsec / 1000ULL;
}

void bsp_timer_init(void)
{
    if (s_boot_us == 0ULL) s_boot_us = raw_mono_us();
}

uint64_t bsp_timer_get_us64(void)
{
    if (s_boot_us == 0ULL) s_boot_us = raw_mono_us();
    return raw_mono_us() - s_boot_us;
}

uint32_t bsp_timer_get_ms(void)
{
    return (uint32_t)(bsp_timer_get_us64() / 1000ULL);
}

void bsp_udelay(uint32_t us)
{
    struct timespec ts = { (time_t)(us / 1000000U), (long)((us % 1000000U) * 1000UL) };
    nanosleep(&ts, NULL);
}

void bsp_mdelay(uint32_t ms)
{
    struct timespec ts = { (time_t)(ms / 1000U), (long)((ms % 1000U) * 1000000UL) };
    nanosleep(&ts, NULL);
}

/* ---- Keys & Automation Script ---- */
static pthread_mutex_t s_key_mtx = PTHREAD_MUTEX_INITIALIZER;
static bool s_key_held[8] = {0};
static epass_key_t s_pulse_key = EPASS_KEY_NONE;
static uint64_t s_pulse_until_us = 0ULL;

void sim_key_set_held(epass_key_t key, bool down)
{
    if ((int)key < 1 || (int)key >= 8) return;
    pthread_mutex_lock(&s_key_mtx);
    s_key_held[(int)key] = down;
    pthread_mutex_unlock(&s_key_mtx);
}

void sim_key_pulse(epass_key_t key, uint32_t hold_ms)
{
    if ((int)key < 1 || (int)key >= 8) return;
    pthread_mutex_lock(&s_key_mtx);
    s_pulse_key = key;
    s_pulse_until_us = bsp_timer_get_us64() + (uint64_t)hold_ms * 1000ULL;
    pthread_mutex_unlock(&s_key_mtx);
}

void bsp_lradc_init(void) {}
uint32_t bsp_lradc_read_raw(void) { return 63U; }
uint32_t bsp_lradc_read_mv(void)  { return 1900U; }

epass_key_t bsp_lradc_poll_key(uint32_t board_rev)
{
    (void)board_rev;
    epass_key_t res = EPASS_KEY_NONE;
    uint64_t now = bsp_timer_get_us64();
    pthread_mutex_lock(&s_key_mtx);
    if (s_pulse_key != EPASS_KEY_NONE) {
        if (now < s_pulse_until_us) {
            res = s_pulse_key;
        } else {
            s_pulse_key = EPASS_KEY_NONE;
        }
    }
    if (res == EPASS_KEY_NONE) {
        for (int i = 1; i < 8; i++) {
            if (s_key_held[i]) {
                res = (epass_key_t)i;
                break;
            }
        }
    }
    pthread_mutex_unlock(&s_key_mtx);
    return res;
}

void bsp_gpadc_init(void) {}
void bsp_gpadc_init_for_board(uint32_t board_rev) { (void)board_rev; }
int  bsp_gpadc_read_battery_raw(void) { return 2620; }
void bsp_battery_calc_from_raw(int raw, bsp_battery_info_t *out)
{
    (void)raw;
    if (!out) return;
    out->raw = 2620;
    out->voltage_mv = 4380U;
    out->percent = 88;
    out->present = true;
    out->charging = true;
    out->capacity_reliable = false;
}
bool bsp_battery_read(bsp_battery_info_t *out)
{
    bsp_battery_calc_from_raw(2620, out);
    return true;
}
const char *bsp_key_name(epass_key_t k)
{
    static const char *const names[8] = { "NONE", "KEY0", "KEY1", "KEY2", "KEY3", "KEY4", "KEY5", "KEY6" };
    return ((int)k >= 0 && (int)k < 8) ? names[(int)k] : "?";
}

/* Script runner thread: supports wait:<ms>, key:<0..4>, hold:<0..4>:<ms>, theme:<0..5>, launch_anim:<0..5>, scr:<name>, shot:<path> */
static pthread_t   s_script_tid;
static bool        s_script_running = false;
static atomic_bool s_script_stop = false;
static char        s_script_buf[2048];

static void *sim_script_thread(void *arg)
{
    (void)arg;
    char *saveptr = NULL;
    char *tok = strtok_r(s_script_buf, ",", &saveptr);
    while (tok && !atomic_load(&s_script_stop) && !sim_should_quit()) {
        while (*tok == ' ' || *tok == '\t') tok++;
        if (strncmp(tok, "wait:", 5) == 0) {
            uint32_t ms = (uint32_t)atoi(tok + 5);
            uint64_t end = bsp_timer_get_us64() + (uint64_t)ms * 1000ULL;
            while (bsp_timer_get_us64() < end && !atomic_load(&s_script_stop) && !sim_should_quit()) {
                bsp_mdelay(20U);
            }
        } else if (strncmp(tok, "key:", 4) == 0) {
            int k = atoi(tok + 4);
            printf("[sim_script] key:%d\n", k);
            if (k >= 0 && k <= 4) {
                sim_key_pulse((epass_key_t)(k + 1), 90U);
                bsp_mdelay(140U);
            }
        } else if (strncmp(tok, "theme:", 6) == 0) {
            const char *arg = tok + 6;
            ui_theme_refresh_list();
            int th = -1;
            bool is_num = (arg[0] != '\0');
            for (const char *p = arg; *p; p++) {
                if (!isdigit((unsigned char)*p)) { is_num = false; break; }
            }
            th = is_num ? atoi(arg) : ui_theme_find_by_id(arg);
            if (th >= 0 && th < ui_theme_count()) {
                printf("[sim_script] theme:%s -> idx=%d (%s)\n", arg, th, ui_theme_id(th));
                ui_backend_theme_set(th);
            } else {
                printf("[sim_script] theme:%s not found\n", arg);
            }
        } else if (strncmp(tok, "launch_anim:", 12) == 0) {
            const char *arg = tok + 12;
            extern void epass_play_theme_launch_anim_by_id(const char *theme_id);
            ui_theme_refresh_list();
            const char *tid = NULL;
            bool is_num = (arg[0] != '\0');
            for (const char *p = arg; *p; p++) {
                if (!isdigit((unsigned char)*p)) { is_num = false; break; }
            }
            if (is_num) {
                tid = ui_theme_id(atoi(arg));
            } else if (syscfg_is_valid_theme_id(arg)) {
                tid = arg;
            }
            printf("[sim_script] launch_anim:%s -> %s\n", arg, (tid && tid[0]) ? tid : "prts");
            epass_play_theme_launch_anim_by_id((tid && tid[0]) ? tid : "prts");
        } else if (strncmp(tok, "scr:", 4) == 0) {
            printf("[sim_script] scr:%s\n", tok + 4);
            ui_host_show_screen(tok + 4);
        } else if (strncmp(tok, "app:", 4) == 0) {
            printf("[sim_script] app:%s\n", tok + 4);
            epass_app_id_t aid = epass_apps_find_by_slug(tok + 4);
            if (aid != EPASS_APP_NONE) epass_apps_request_launch(aid, "");
        } else if (strncmp(tok, "shot:", 5) == 0) {
            sim_disp_save_screenshot(tok + 5);
        }
        tok = strtok_r(NULL, ",", &saveptr);
    }
    return NULL;
}

void sim_script_start(const char *script)
{
    if (!script || !script[0]) return;
    snprintf(s_script_buf, sizeof(s_script_buf), "%s", script);
    atomic_store(&s_script_stop, false);
    if (pthread_create(&s_script_tid, NULL, sim_script_thread, NULL) == 0) {
        s_script_running = true;
    }
}

void sim_script_stop(void)
{
    if (!s_script_running) return;
    atomic_store(&s_script_stop, true);
    pthread_join(s_script_tid, NULL);
    s_script_running = false;
}

/* ---- PWM / CCU / DMA / SoC / Flash / WDT / I2C / Power ---- */
static uint8_t s_bl = 180U;
void bsp_pwm0_init(void) {}
void bsp_pwm0_set_backlight(uint8_t level_0_to_255) { s_bl = level_0_to_255; }
uint8_t bsp_pwm0_get_backlight(void) { return s_bl; }
void bsp_pwm0_set_brightness_level(int level_1_to_9)
{
    if (level_1_to_9 < 1) level_1_to_9 = 1;
    if (level_1_to_9 > 9) level_1_to_9 = 9;
    s_bl = (uint8_t)(level_1_to_9 * 28);
}

uint32_t bsp_ccu_get_cpu_hz(void) { return 600000000UL; }
uint32_t bsp_ccu_set_cpu_mhz(uint32_t mhz) { return mhz ? mhz : 600U; }
void bsp_wdt_feed(void) {}
void bsp_wdt_reboot_now(void) { sim_request_quit(); _exit(0); }
void bsp_poweroff_assert_pe2(void) { sim_request_quit(); }

void *bsp_dma_pool_alloc(size_t size, size_t align)
{
    if (align < sizeof(void *)) align = sizeof(void *);
    size_t sz = (size + align - 1U) & ~(align - 1U);
    if (sz == 0U) sz = align;
    void *p = aligned_alloc(align, sz);
    if (p) memset(p, 0, sz);
    return p;
}
void bsp_dma_pool_free(void *ptr) { free(ptr); }
uintptr_t bsp_dma_pool_base(void)  { return 0; }
size_t    bsp_dma_pool_total(void) { return 32U * 1024U * 1024U; }
size_t    bsp_dma_pool_used(void)  { return 2U * 1024U * 1024U; }
size_t    bsp_dma_pool_free_bytes(void) { return 30U * 1024U * 1024U; }
uint8_t   __heap_start__[1];
void bsp_dma_cache_clean(const void *addr, size_t size) { (void)addr; (void)size; }
void bsp_dma_cache_invalidate(void *addr, size_t size)  { (void)addr; (void)size; }

static const plat_soc_info_t s_soc = {
    .soc_id = EPASS_SOC_SUNIV_F1C200S,
    .chip_ver_reg = 0x16630000U,
    .dram_mib = 64U,
    .hw_caps = PLAT_CAP_H264_VDEC | PLAT_CAP_AB_OTA,
    .soc_name = "Allwinner F1C200s (Sim)",
    .arch_name = "x86_64-sim",
};
const plat_soc_info_t *plat_soc_get_info(void) { return &s_soc; }
const char *plat_soc_name_from_id(uint32_t soc_id)
{
    (void)soc_id;
    return "Allwinner F1C200s (Sim)";
}

static const spinand_info_t s_nand_info = {
    .name = "Sim-NAND-128MiB",
    .page_size = 2048U,
    .pages_per_block = 64U,
    .num_blocks = 1024U,
};
const spinand_info_t *bsp_spinand_get_info(void) { return &s_nand_info; }
void bsp_spinand_set_read_only(bool ro) { (void)ro; }
bool bsp_spinand_get_unique_id(uint8_t out[16])
{
    if (!out) return false;
    static const uint8_t k_uid[16] = {
        0x53, 0x49, 0x4D, 0x2D, 0x45, 0x50, 0x41, 0x53,
        0x53, 0x2D, 0x55, 0x49, 0x44, 0x30, 0x30, 0x31
    };
    memcpy(out, k_uid, 16);
    return true;
}
bool bsp_mmc_is_present(void) { return true; }
static const mmc_card_info_t s_mmc_info = {
    .present = true,
    .high_capacity = true,
    .sd_v2 = true,
    .clock_hz = 25000000U,
    .bus_width = 4U,
    .capacity_bytes = 32ULL * 1024ULL * 1024ULL * 1024ULL,
    .sector_count = 67108864U,
    .cid = { 0x11223344U, 0x55667788U, 0x99AABBCCU, 0xDDEEFF00U },
};
const mmc_card_info_t *bsp_mmc_get_info(void) { return &s_mmc_info; }
bool    bsp_cardkb_probe(void)    { return false; }
uint8_t bsp_cardkb_read_key(void) { return 0U; }
void bsp_i2c0_init(uint32_t bus_hz) { (void)bus_hz; }
int  bsp_i2c0_read(uint8_t addr7, uint8_t *buf, size_t len) { (void)addr7; (void)buf; (void)len; return -1; }
int  bsp_i2c0_write(uint8_t addr7, const uint8_t *buf, size_t len) { (void)addr7; (void)buf; (void)len; return -1; }
int  bsp_i2c0_write_read(uint8_t addr7, const uint8_t *tx, size_t tx_len, uint8_t *rx, size_t rx_len)
{
    (void)addr7; (void)tx; (void)tx_len; (void)rx; (void)rx_len;
    return -1;
}
int  bsp_i2c0_read_reg(uint8_t addr, uint8_t reg, uint8_t *val) { (void)addr; (void)reg; (void)val; return -1; }
int  bsp_i2c0_write_reg(uint8_t addr, uint8_t reg, uint8_t val) { (void)addr; (void)reg; (void)val; return -1; }
void bsp_reboot_to_fel(void) { sim_request_quit(); }

/* ---- USB / Wi-Fi / OTA / MPy / PowerGov / Net / Screenshot / Epapp stubs ---- */
static usb_svc_mode_t s_usb_mode = USB_SVC_MODE_EPASS;
void usb_service_init(usb_svc_mode_t initial_mode, usb_dirty_notify_fn_t dirty_cb)
{
    s_usb_mode = initial_mode;
    (void)dirty_cb;
}
int  usb_service_set_mode(usb_svc_mode_t mode) { s_usb_mode = mode; return 0; }
int  usb_service_set_mode_async(usb_svc_mode_t mode, uint32_t delay_ms) { (void)delay_ms; s_usb_mode = mode; return 0; }
usb_svc_mode_t usb_service_get_mode(void) { return s_usb_mode; }
int  usb_service_enter_temp_rndis(usb_svc_mode_t *saved_mode) { if (saved_mode) *saved_mode = s_usb_mode; s_usb_mode = USB_SVC_MODE_RNDIS; return 0; }
int  usb_service_enter_temp_fido(usb_svc_mode_t *saved_mode)  { if (saved_mode) *saved_mode = s_usb_mode; s_usb_mode = USB_SVC_MODE_FIDO; return 0; }
void usb_service_restore_temp_mode(usb_svc_mode_t saved_mode) { s_usb_mode = saved_mode; }
bool usb_fido_rx_pop(uint8_t out_pkt[64], uint32_t timeout_ms) { (void)out_pkt; bsp_mdelay(timeout_ms > 20U ? 20U : timeout_ms); return false; }
int  usb_fido_tx_packet(const uint8_t pkt[64], uint32_t timeout_ms) { (void)pkt; (void)timeout_ms; return 0; }
int  usb_fido_kbd_type_ascii(const char *str, bool press_enter) { printf("[sim_fido_kbd] type: %s%s\n", str ? str : "", press_enter ? "<Enter>" : ""); return 0; }
int  usb_fido_kbd_type_login(const char *u, const char *p, bool enter) { printf("[sim_fido_kbd] login: %s / (%zu chars)%s\n", u ? u : "", p ? strlen(p) : 0U, enter ? "<Enter>" : ""); return 0; }
const char *usb_service_mode_name(usb_svc_mode_t mode)
{
    static const char *const n[7] = { "MTP", "SERIAL", "RNDIS", "NONE", "MSC", "EPASS", "FIDO" };
    return ((int)mode >= 0 && (int)mode < 7) ? n[(int)mode] : "EPASS";
}
const char *usb_service_get_serial(void) { return "SIM-EPASS-0001"; }
const char *usb_service_get_factory_serial(void) { return "SIM-EPASS-0001"; }
bool usb_service_is_configured(void) { return true; }
bool usb_service_is_transfer_active(void) { return false; }
bool usb_service_is_upload_active(void) { return false; }
int  usb_service_poll_frame_link(void) { return 0; }

void power_gov_tick(bool ui_busy) { (void)ui_busy; }
void power_gov_init(void) {}
void power_gov_boost_now(void) {}
void power_gov_notify_event(void) {}
void mpy_app_host_init(void) {}
void mpy_app_host_rescan(void) {}
int  mpy_app_host_count(void) { return 0; }
const mpy_app_entry_t *mpy_app_host_get(int idx) { (void)idx; return NULL; }
int  mpy_app_host_launch(int idx) { (void)idx; return -1; }
int  mpy_app_host_eval(const char *code, char *out_buf, size_t out_sz)
{
    (void)code;
    if (out_buf && out_sz) out_buf[0] = '\0';
    return -1;
}
int  mpy_app_host_run_file(const char *path, char *out_buf, size_t out_sz)
{
    (void)path;
    if (out_buf && out_sz) out_buf[0] = '\0';
    return -1;
}

int  wifi_sta_probe(void) { return -1; }
int  wifi_sta_scan(wifi_ap_info_t *out_aps, size_t max_aps, uint32_t timeout_ms)
{
    (void)out_aps; (void)max_aps; (void)timeout_ms;
    return 0;
}
int  wifi_sta_join(const char *ssid, const char *password, uint32_t timeout_ms)
{
    (void)ssid; (void)password; (void)timeout_ms;
    return -1;
}
int  wifi_sta_disconnect(void) { return 0; }
void wifi_sta_start_auto_connect_task(void) {}
void wifi_sta_get_status(wifi_sta_status_t *out) { if (out) memset(out, 0, sizeof(*out)); }
bool wifi_sta_is_active(void) { return false; }
const char *wifi_sec_name(wifi_sec_t sec) { (void)sec; return "NONE"; }
const char *wifi_state_name(wifi_state_t st) { (void)st; return "DOWN"; }

bool ota_is_trial_pending(void) { return false; }
bool ota_needs_confirm(void) { return false; }
int  ota_confirm_current_slot(void) { return 0; }
int  ota_inspect_file(const char *path, ota_image_info_t *out, char *err_buf, size_t err_sz)
{
    (void)path;
    if (out) memset(out, 0, sizeof(*out));
    if (err_buf && err_sz) snprintf(err_buf, err_sz, "OTA unavailable in simulator");
    return OTA_ERR_IO;
}
int  ota_flash_file(const char *path, ota_progress_cb_t cb, void *cb_ctx, char *err_buf, size_t err_sz)
{
    (void)path; (void)cb; (void)cb_ctx;
    if (err_buf && err_sz) snprintf(err_buf, err_sz, "OTA unavailable in simulator");
    return OTA_ERR_IO;
}
int  ota_request_rollback(char *err_buf, size_t err_sz)
{
    if (err_buf && err_sz) snprintf(err_buf, err_sz, "Rollback unavailable in simulator");
    return OTA_ERR_NO_BACKUP;
}
int  ota_request_bootloader(void) { return 0; }
int  ota_get_status(ota_status_t *out) { if (out) memset(out, 0, sizeof(*out)); return 0; }

void net_service_get_status(net_status_t *out) { if (out) memset(out, 0, sizeof(*out)); }
bool net_service_is_busy(void) { return false; }
void net_service_format_summary(char *buf, size_t sz) { if (buf && sz) snprintf(buf, sz, "Sim Offline"); }
int  screenshot_capture_to_file(const char *path) { return sim_disp_save_screenshot(path) ? 0 : -1; }

void cli_shell_process_line(const char *line, void (*out)(const char *, void *), void *ctx)
{
    if (out) out("[sim] shell command executed\n", ctx);
    (void)line;
}

/* Dynamic .epapp loader stub for PC simulator (ARM ELF cannot execute natively on x86_64) */
int epapp_run_file_ex(const char *ff_path, int argc, char **argv, char *err_buf, size_t err_cap)
{
    (void)argc;
    (void)argv;
    printf("[sim] Dynamic ARM .epapp '%s' skipped on x86_64 simulator\n",
           ff_path ? ff_path : "");
    if (err_buf && err_cap > 0U) {
        snprintf(err_buf, err_cap, "PC 模拟器不支持直接运行 ARM .epapp");
    }
    return -1;
}

int epapp_run_file(const char *ff_path, int argc, char **argv)
{
    return epapp_run_file_ex(ff_path, argc, argv, NULL, 0U);
}
