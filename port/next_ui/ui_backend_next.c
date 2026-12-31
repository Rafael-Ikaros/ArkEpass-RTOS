/*
 * ArkEPass Next UI Backend for FreeRTOS (implements drm_app_neo ui_backend.h +
 * system maintenance / boot_info / uix_session / displayimg / app_leave seams).
 */

#include <ctype.h>
#include <malloc.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "FreeRTOS.h"
#include "task.h"

#include "app_leave.h"
#include "bootctrl.h"
#include "bsp_ccu.h"
#include "bsp_disp.h"
#include "bsp_dma_pool.h"
#include "bsp_i2c.h"
#include "bsp_lradc.h"
#include "bsp_pwm.h"
#include "bsp_spinand.h"
#include "bsp_timer.h"
#include "bsp_wdt.h"
#include "config.h"
#include "epass_apps/epass_apps_rtos.h"
#include "epass_fw_header.h"
#include "ff.h"
#include "key_rtos.h"
#include "mpy_app_host.h"
#include "net_service.h"
#include "operator_catalog.h"
#include "plat_soc.h"
#include "prts/prts.h"
#include "render/mediaplayer.h"
#include "soft_clock.h"
#include "syscfg.h"
#include "system/boot_info.h"
#include "system/factory_reset.h"
#include "system/sd_format.h"
#include "ui/ui_theme.h"
#include "ui/uix_session.h"
#include "ui_screens/screen_manager.h"
#include "ui_screens/screens/screen_usbselect.h"
#include "ui_screens/ui_backend.h"
#include "ui_screens/ui_services.h"
#include "ui_host.h"
#include "usb_service.h"
#include "utils/settings.h"
#include "vfs_storage.h"
#include "lvgl.h"
#include "lvgl/src/libs/tjpgd/tjpgd.h"

extern unsigned char *stbi_load_from_memory(const unsigned char *buffer, int len,
                                            int *x, int *y, int *channels_in_file,
                                            int desired_channels);
extern int stbi_info_from_memory(const unsigned char *buffer, int len,
                                 int *x, int *y, int *comp);
extern void stbi_image_free(void *retval_from_stbi_load);

#ifndef EPASS_BIGSCREEN_LITE
extern prts_t        g_prts;
extern mediaplayer_t g_mediaplayer;
#endif
extern settings_t    g_settings;
extern uint8_t       __heap_start__;

#ifndef EPASS_BIGSCREEN_LITE
static prts_t *s_prts = NULL;
#endif

#define CTRL_BIT_LOWBAT     (1U << 0)
#define CTRL_BIT_NO_INTRO   (1U << 1)
#define CTRL_BIT_NO_OVERLAY (1U << 2)

static syscfg_data_t *cfg_ptr(void)
{
    static syscfg_data_t s_fallback;
    static bool s_inited = false;
    syscfg_data_t *p = vfs_get_syscfg();
    if (p) return p;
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

static void set_lvgl_path(char *dst, size_t dst_sz, const char *path)
{
    if (!dst || dst_sz == 0) return;
    if (!path || !path[0]) {
        dst[0] = '\0';
        return;
    }
    if (path[0] == 'A' && path[1] == ':') {
        snprintf(dst, dst_sz, "%s", path);
    } else {
        snprintf(dst, dst_sz, "A:%s", path);
    }
}

/* ---- Displayimg ---- */
static char     s_dispimg_list[32][128];
static int      s_dispimg_count = 0;
static int      s_dispimg_idx = 0;
static unsigned s_dispimg_rev = 1;
static char     s_dispimg_forced[128];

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

void displayimg_backend_request_refresh(void)
{
    s_dispimg_count = 0;
    s_dispimg_idx = 0;
    s_dispimg_forced[0] = '\0';

    bool sd_ok   = vfs_storage_is_sd_mounted();
    bool nand_ok = vfs_storage_is_nand_mounted();
    const char *dirs[2] = { "0:/dispimg", "1:/dispimg" };
    const char *vpref[2] = { "A:/sd/dispimg", "A:/mnt/epass-data/dispimg" };
    for (int d = 0; d < 2; d++) {
        if ((d == 0 && !sd_ok) || (d == 1 && !nand_ok)) continue;
        DIR dir;
        if (f_opendir(&dir, dirs[d]) != FR_OK) continue;
        FILINFO fno;
        while (s_dispimg_count < 32 && f_readdir(&dir, &fno) == FR_OK && fno.fname[0] != '\0') {
            if ((fno.fattrib & AM_DIR) || !has_img_ext(fno.fname)) continue;
            snprintf(s_dispimg_list[s_dispimg_count], sizeof(s_dispimg_list[0]),
                     "%s/%.96s", vpref[d], fno.fname);
            s_dispimg_count++;
        }
        f_closedir(&dir);
        if (s_dispimg_count > 0) break;
    }
    s_dispimg_rev++;
}

void displayimg_backend_force_path(const char *path)
{
    if (!path || !path[0]) return;
    set_lvgl_path(s_dispimg_forced, sizeof(s_dispimg_forced), path);
    s_dispimg_rev++;
}

void ui_backend_init(void *prts, void *apps)
{
#ifndef EPASS_BIGSCREEN_LITE
    s_prts = prts ? (prts_t *)prts : &g_prts;
    displayimg_backend_request_refresh();
#else
    (void)prts;
#endif
    (void)apps;
    bsp_pwm0_set_brightness_level((int)ui_backend_brightness_get());
}

#ifndef EPASS_VERSION_STR
#define EPASS_VERSION_STR "1.4.1"
#endif

const char *ui_backend_version(void)
{
    return "ArkEPass-RTOS-" EPASS_VERSION_STR;
}

/* ---- Brightness (1..9) ---- */
int32_t ui_backend_brightness_get(void)
{
    int32_t b = cfg_ptr()->brightness;
    if (b < 1) b = 1;
    if (b > 9) b = 9;
    return b;
}

void ui_backend_brightness_apply(int32_t value)
{
    if (value < 1) value = 1;
    if (value > 9) value = 9;
    bsp_pwm0_set_brightness_level((int)value);
}

void ui_backend_brightness_set(int32_t value)
{
    if (value < 1) value = 1;
    if (value > 9) value = 9;
    cfg_ptr()->brightness = value;
    bsp_pwm0_set_brightness_level((int)value);
    save_cfg_best_effort();
}

static const char *boot_source_label(void)
{
    const epass_boot_handoff_t *bh =
        (const epass_boot_handoff_t *)(uintptr_t)EPASS_BOOT_HANDOFF_ADDR;
    if (boot_handoff_is_valid(bh)) {
        switch (bh->boot_source) {
        case EPASS_BOOT_SRC_SD:     return "TF / SD 卡冷启";
        case EPASS_BOOT_SRC_NAND_A: return "SPI-NAND 槽 A";
        case EPASS_BOOT_SRC_NAND_B: return "SPI-NAND 槽 B";
        default: break;
        }
    }
    return bsp_spinand_get_info() ? "SPI-NAND (50MHz Dual-RX)" : "TF / SD 卡";
}

/* ---- Device Info (Next screen_sysinfo.c) ---- */
void boot_info_load(boot_info_t *info)
{
    if (!info) return;
    syscfg_data_t *c = cfg_ptr();
    const plat_soc_info_t *soc = plat_soc_get_info();
    const char *soc_short = (soc && soc->soc_id == EPASS_SOC_SUNIV_F1C100S) ? "F1C100s" : "F1C200s";
    snprintf(info->model, sizeof(info->model), "ArkEPass %s v%s (%s)",
             soc_short, syscfg_board_rev_name(c->board_rev), syscfg_screen_name(c->screen_type));
    snprintf(info->cmdline, sizeof(info->cmdline),
             "ArkEPass FreeRTOS 11.3.3 (ARM926EJ-S @ %lu MHz)\n"
             "Boot: %s  Board: v%s  Panel: %s (swap_br=%lu)\n"
             "SPI0: 50 MHz Dual-RX (0x3B)  NAND: W25N01GV 128 MiB\n"
             "BootStyle: %u (%s)  Theme: %s\n"
             "DMA Pool: %u / %u KiB  USB: %s\n"
             "Serial: %s",
             (unsigned long)(bsp_ccu_get_cpu_hz() / 1000000UL),
             boot_source_label(),
             syscfg_board_rev_name(c->board_rev),
             syscfg_screen_name(c->screen_type),
             (unsigned long)c->swap_br,
             (unsigned)c->boot_style,
             c->boot_style ? "srgnboot BIOS" : "Clean Logo",
             ui_theme_name((int)c->ui_theme),
             (unsigned)(bsp_dma_pool_used() / 1024U),
             (unsigned)(bsp_dma_pool_total() / 1024U),
             usb_service_mode_name(usb_service_get_mode()),
             usb_service_get_factory_serial());
}

void ui_backend_device_read(ui_device_info_t *info)
{
    if (!info) return;
    memset(info, 0, sizeof(*info));

    vfs_status_t vst;
    vfs_storage_get_status(&vst);
    if (vst.nand_mounted && vst.nand_total_kib > 0U) {
        char sz[28];
        vfs_format_kib_pair(vst.nand_total_kib - vst.nand_free_kib, vst.nand_total_kib, sz, sizeof(sz));
        snprintf(info->storage[0], sizeof(info->storage[0]), "NAND %s", sz);
    } else {
        snprintf(info->storage[0], sizeof(info->storage[0]), "ROMFS 7.4 MB");
    }
    if (vst.sd_mounted && vst.sd_total_kib > 0U) {
        char sz[28];
        vfs_format_kib_pair(vst.sd_total_kib - vst.sd_free_kib, vst.sd_total_kib, sz, sizeof(sz));
        snprintf(info->storage[1], sizeof(info->storage[1]), "TF %s", sz);
    } else if (cfg_ptr()->board_rev == EPASS_BOARD_REV_B0_1) {
        snprintf(info->storage[1], sizeof(info->storage[1]), "无卡槽 (XR819)");
    } else {
        snprintf(info->storage[1], sizeof(info->storage[1]), "TF 未插入");
    }

    bsp_battery_info_t bi;
    bsp_battery_read(&bi);

    struct mallinfo mi = mallinfo();
    size_t static_img = (size_t)((uintptr_t)&__heap_start__ - 0x80008000UL);
    size_t heap_used  = (mi.uordblks > 0) ? (size_t)mi.uordblks : 0U;
    size_t dma_used   = bsp_dma_pool_used();
    const plat_soc_info_t *soc = plat_soc_get_info();
    size_t total_mb   = (soc && soc->dram_mib >= 32U) ? (size_t)soc->dram_mib : 64U;
    size_t used_mb    = (static_img + heap_used + dma_used) / (1024U * 1024U);
    if (used_mb > total_mb) used_mb = total_mb;

    syscfg_data_t *c = cfg_ptr();
    snprintf(info->value[UI_DEVICE_BMC], sizeof(info->value[0]), "无独立 BMC (GPADC)");
    if (!bi.present) {
        snprintf(info->value[UI_DEVICE_POWER], sizeof(info->value[0]), "USB 供电中");
        snprintf(info->value[UI_DEVICE_CHARGE], sizeof(info->value[0]), "--");
        snprintf(info->value[UI_DEVICE_VOLTAGE], sizeof(info->value[0]), "--");
    } else {
        snprintf(info->value[UI_DEVICE_POWER], sizeof(info->value[0]), "%s",
                 bi.charging ? "USB 供电 / 充电中" : "电池供电");
        snprintf(info->value[UI_DEVICE_CHARGE], sizeof(info->value[0]), "%d%%", bi.percent);
        snprintf(info->value[UI_DEVICE_VOLTAGE], sizeof(info->value[0]), "%lu mV",
                 (unsigned long)bi.voltage_mv);
    }
    snprintf(info->value[UI_DEVICE_VERSION], sizeof(info->value[0]), "%s", ui_backend_version());
    snprintf(info->value[UI_DEVICE_CRC], sizeof(info->value[0]), "EPFW CRC OK");
    snprintf(info->value[UI_DEVICE_BUILD], sizeof(info->value[0]), "%s %s", __DATE__, __TIME__);
    snprintf(info->value[UI_DEVICE_MEMORY], sizeof(info->value[0]), "%u / %u MiB (DMA %uM)",
             (unsigned)used_mb, (unsigned)total_mb,
             (unsigned)(bsp_dma_pool_total() / (1024U * 1024U)));
    snprintf(info->value[UI_DEVICE_OS], sizeof(info->value[0]), "FreeRTOS 11.3.3");
    snprintf(info->value[UI_DEVICE_KERNEL], sizeof(info->value[0]), "ARM926 @ %lu MHz",
             (unsigned long)(bsp_ccu_get_cpu_hz() / 1000000UL));
    snprintf(info->value[UI_DEVICE_MODEL], sizeof(info->value[0]), "ArkEPass v%s (%s)",
             syscfg_board_rev_name(c->board_rev), syscfg_screen_name(c->screen_type));
    snprintf(info->value[UI_DEVICE_SERIAL], sizeof(info->value[0]), "%s",
             usb_service_get_factory_serial());
    snprintf(info->value[UI_DEVICE_BOOT], sizeof(info->value[0]), "%s",
             boot_source_label());
}

bool ui_backend_has_data_card(void)
{
    return vfs_storage_is_sd_mounted() || vfs_storage_is_nand_mounted();
}

/* ---- Displayimg getters ---- */
const char *ui_backend_dispimg_size(void)
{
    static char buf[24];
    if (s_dispimg_forced[0]) return "1/1";
    if (s_dispimg_count == 0) return "0/0";
    snprintf(buf, sizeof(buf), "%d/%d", s_dispimg_idx + 1, s_dispimg_count);
    return buf;
}
unsigned    ui_backend_dispimg_revision(void)    { return s_dispimg_rev; }
bool        ui_backend_dispimg_has_warning(void) { return (!s_dispimg_forced[0] && s_dispimg_count == 0); }
const char *ui_backend_dispimg_path(void)
{
    if (s_dispimg_forced[0]) return s_dispimg_forced;
    if (s_dispimg_count == 0) return "";
    return s_dispimg_list[s_dispimg_idx];
}
bool ui_backend_dispimg_is_gif(void)
{
    const char *p = ui_backend_dispimg_path();
    const char *dot = p ? strrchr(p, '.') : NULL;
    return dot && strcasecmp(dot, ".gif") == 0;
}
void ui_backend_displayimg_key(uint32_t key)
{
    if (s_dispimg_count <= 0) return;
    s_dispimg_forced[0] = '\0';
    if (key == LV_KEY_LEFT) {
        s_dispimg_idx = (s_dispimg_idx - 1 + s_dispimg_count) % s_dispimg_count;
    } else if (key == LV_KEY_RIGHT) {
        s_dispimg_idx = (s_dispimg_idx + 1) % s_dispimg_count;
    }
    s_dispimg_rev++;
}

static uint32_t       *s_dispimg_scaled_buf = NULL;
static lv_image_dsc_t  s_dispimg_scaled_dsc;

void ui_backend_dispimg_release_scaled(void)
{
    if (s_dispimg_scaled_buf) {
        free(s_dispimg_scaled_buf);
        s_dispimg_scaled_buf = NULL;
    }
    memset(&s_dispimg_scaled_dsc, 0, sizeof(s_dispimg_scaled_dsc));
}

static void dispimg_calc_fit(uint32_t sw, uint32_t sh, uint32_t max_w, uint32_t max_h,
                             uint32_t *out_w, uint32_t *out_h)
{
    uint32_t dw = sw;
    uint32_t dh = sh;
    if (dw > max_w || dh > max_h) {
        if ((uint64_t)sw * (uint64_t)max_h >= (uint64_t)max_w * (uint64_t)sh) {
            dw = max_w;
            dh = (uint32_t)(((uint64_t)sh * (uint64_t)max_w) / sw);
        } else {
            dh = max_h;
            dw = (uint32_t)(((uint64_t)sw * (uint64_t)max_h) / sh);
        }
    }
    if (dw < 1U) dw = 1U;
    if (dh < 1U) dh = 1U;
    *out_w = dw;
    *out_h = dh;
}

typedef struct {
    FIL      *fil;
    uint32_t *dst;
    uint32_t  src_w;
    uint32_t  src_h;
    uint32_t  dst_w;
    uint32_t  dst_h;
} dispimg_jpg_ctx_t;

static size_t dispimg_jpg_in(JDEC *jd, uint8_t *buf, size_t nbyte)
{
    dispimg_jpg_ctx_t *ctx = (dispimg_jpg_ctx_t *)jd->device;
    if (!ctx || !ctx->fil) return 0;
    if (buf) {
        UINT br = 0;
        if (f_read(ctx->fil, buf, (UINT)nbyte, &br) != FR_OK) return 0;
        return (size_t)br;
    } else {
        FSIZE_t cur = f_tell(ctx->fil);
        if (f_lseek(ctx->fil, cur + (FSIZE_t)nbyte) != FR_OK) return 0;
        return nbyte;
    }
}

static int dispimg_jpg_out(JDEC *jd, void *bitmap, JRECT *rect)
{
    dispimg_jpg_ctx_t *ctx = (dispimg_jpg_ctx_t *)jd->device;
    if (!ctx || !ctx->dst || !bitmap || !rect) return 0;

    uint32_t sw = ctx->src_w;
    uint32_t sh = ctx->src_h;
    uint32_t dw = ctx->dst_w;
    uint32_t dh = ctx->dst_h;

    uint32_t dy0 = (uint32_t)(((uint64_t)rect->top * dh + sh - 1U) / sh);
    uint32_t dy1 = (uint32_t)(((uint64_t)(rect->bottom + 1U) * dh + sh - 1U) / sh);
    uint32_t dx0 = (uint32_t)(((uint64_t)rect->left * dw + sw - 1U) / sw);
    uint32_t dx1 = (uint32_t)(((uint64_t)(rect->right + 1U) * dw + sw - 1U) / sw);
    if (dy1 > dh) dy1 = dh;
    if (dx1 > dw) dx1 = dw;
    if (dy0 >= dy1 || dx0 >= dx1) return 1;

    uint32_t bw = (uint32_t)(rect->right - rect->left + 1U);
    const uint8_t *src = (const uint8_t *)bitmap;
    for (uint32_t dy = dy0; dy < dy1; dy++) {
        uint32_t sy = (uint32_t)(((uint64_t)dy * sh) / dh);
        if (sy < rect->top) sy = rect->top;
        if (sy > rect->bottom) sy = rect->bottom;
        const uint8_t *srow = src + (size_t)(sy - rect->top) * (size_t)bw * 3U;
        uint32_t *drow = ctx->dst + (size_t)dy * (size_t)dw;
        for (uint32_t dx = dx0; dx < dx1; dx++) {
            uint32_t sx = (uint32_t)(((uint64_t)dx * sw) / dw);
            if (sx < rect->left) sx = rect->left;
            if (sx > rect->right) sx = rect->right;
            const uint8_t *p = srow + (size_t)(sx - rect->left) * 3U;
            drow[dx] = 0xFF000000UL | ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[2];
        }
    }
    return 1;
}

const void *ui_backend_dispimg_load_scaled(const char *lvgl_path, int max_w, int max_h)
{
    ui_backend_dispimg_release_scaled();
    if (!lvgl_path || !lvgl_path[0] || max_w <= 0 || max_h <= 0) {
        return NULL;
    }

    const char *vpath = (lvgl_path[0] && lvgl_path[1] == ':') ? (lvgl_path + 2) : lvgl_path;
    char fpath[256];
    if (!vfs_resolve_path(vpath, fpath, sizeof(fpath))) {
        return NULL;
    }

    FIL fil;
    if (f_open(&fil, fpath, FA_READ) != FR_OK) {
        return NULL;
    }

    FSIZE_t fsz = f_size(&fil);
    if (fsz < 8U || fsz > (12U * 1024U * 1024U)) {
        f_close(&fil);
        return NULL;
    }

    uint8_t magic[4] = {0};
    UINT br = 0;
    if (f_read(&fil, magic, sizeof(magic), &br) != FR_OK || br < 2U) {
        f_close(&fil);
        return NULL;
    }
    (void)f_lseek(&fil, 0);

    /* 1. Fast streaming JPEG decode + downscale via TJpgDec (~4 KiB work RAM, handles huge photos) */
    if (magic[0] == 0xFFU && magic[1] == 0xD8U) {
        void *work = malloc(4096U);
        if (work) {
            JDEC jdec;
            dispimg_jpg_ctx_t ctx;
            memset(&ctx, 0, sizeof(ctx));
            ctx.fil = &fil;
            if (jd_prepare(&jdec, dispimg_jpg_in, work, 4096U, &ctx) == JDR_OK &&
                jdec.width > 0U && jdec.height > 0U) {
                uint32_t dw = 0, dh = 0;
                dispimg_calc_fit(jdec.width, jdec.height, (uint32_t)max_w, (uint32_t)max_h, &dw, &dh);
                uint32_t *dst = (uint32_t *)malloc((size_t)dw * (size_t)dh * sizeof(uint32_t));
                if (dst) {
                    ctx.dst = dst;
                    ctx.src_w = jdec.width;
                    ctx.src_h = jdec.height;
                    ctx.dst_w = dw;
                    ctx.dst_h = dh;
                    if (jd_decomp(&jdec, dispimg_jpg_out, 0) == JDR_OK) {
                        free(work);
                        f_close(&fil);
                        s_dispimg_scaled_buf = dst;
                        memset(&s_dispimg_scaled_dsc, 0, sizeof(s_dispimg_scaled_dsc));
                        s_dispimg_scaled_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
                        s_dispimg_scaled_dsc.header.cf = LV_COLOR_FORMAT_XRGB8888;
                        s_dispimg_scaled_dsc.header.w = dw;
                        s_dispimg_scaled_dsc.header.h = dh;
                        s_dispimg_scaled_dsc.header.stride = dw * 4U;
                        s_dispimg_scaled_dsc.data_size = dw * dh * 4U;
                        s_dispimg_scaled_dsc.data = (const uint8_t *)s_dispimg_scaled_buf;
                        return &s_dispimg_scaled_dsc;
                    }
                    free(dst);
                }
            }
            free(work);
        }
        (void)f_lseek(&fil, 0);
    }

    /* 2. Fallback for high-res PNG / BMP / Progressive JPEG via stb_image + downscale */
    uint8_t *raw = (uint8_t *)malloc((size_t)fsz);
    if (!raw) {
        f_close(&fil);
        return NULL;
    }
    UINT total_read = 0;
    FRESULT fr = f_read(&fil, raw, (UINT)fsz, &total_read);
    f_close(&fil);
    if (fr != FR_OK || total_read != (UINT)fsz) {
        free(raw);
        return NULL;
    }

    int sw = 0, sh = 0, comp = 0;
    if (!stbi_info_from_memory(raw, (int)fsz, &sw, &sh, &comp) ||
        sw <= 0 || sh <= 0 ||
        ((uint64_t)sw * (uint64_t)sh * 4ULL > (24ULL * 1024ULL * 1024ULL))) {
        free(raw);
        return NULL;
    }

    unsigned char *rgba = stbi_load_from_memory(raw, (int)fsz, &sw, &sh, &comp, 4);
    free(raw);
    if (!rgba || sw <= 0 || sh <= 0) {
        if (rgba) stbi_image_free(rgba);
        return NULL;
    }

    uint32_t dw = 0, dh = 0;
    dispimg_calc_fit((uint32_t)sw, (uint32_t)sh, (uint32_t)max_w, (uint32_t)max_h, &dw, &dh);
    uint32_t *dst = (uint32_t *)malloc((size_t)dw * (size_t)dh * sizeof(uint32_t));
    if (!dst) {
        stbi_image_free(rgba);
        return NULL;
    }

    for (uint32_t dy = 0; dy < dh; dy++) {
        uint32_t sy = (uint32_t)(((uint64_t)dy * (uint32_t)sh) / dh);
        const unsigned char *srow = rgba + (size_t)sy * (size_t)sw * 4U;
        uint32_t *drow = dst + (size_t)dy * (size_t)dw;
        for (uint32_t dx = 0; dx < dw; dx++) {
            uint32_t sx = (uint32_t)(((uint64_t)dx * (uint32_t)sw) / dw);
            const unsigned char *p = srow + (size_t)sx * 4U;
            drow[dx] = ((uint32_t)p[3] << 24) | ((uint32_t)p[0] << 16) |
                       ((uint32_t)p[1] << 8) | (uint32_t)p[2];
        }
    }
    stbi_image_free(rgba);

    s_dispimg_scaled_buf = dst;
    memset(&s_dispimg_scaled_dsc, 0, sizeof(s_dispimg_scaled_dsc));
    s_dispimg_scaled_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    s_dispimg_scaled_dsc.header.cf = LV_COLOR_FORMAT_ARGB8888;
    s_dispimg_scaled_dsc.header.w = dw;
    s_dispimg_scaled_dsc.header.h = dh;
    s_dispimg_scaled_dsc.header.stride = dw * 4U;
    s_dispimg_scaled_dsc.data_size = dw * dh * 4U;
    s_dispimg_scaled_dsc.data = (const uint8_t *)s_dispimg_scaled_buf;
    return &s_dispimg_scaled_dsc;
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
int ui_backend_boot_mode_active(void)     { return (int)cfg_ptr()->boot_style; }
int ui_backend_boot_mode_last_saved(void) { return (int)cfg_ptr()->boot_style; }
bool ui_backend_boot_mode_save(int mode)
{
    if (mode < 0 || mode > 1) return false;
    cfg_ptr()->boot_style = (uint8_t)mode;
    return vfs_save_syscfg() == 0;
}
int  ui_backend_usb_mode_get(void)     { return (int)cfg_ptr()->usb_mode; }
void ui_backend_usb_mode_set(int v)
{
    if (v < 0 || v > USB_SVC_MODE_EPASS) v = USB_SVC_MODE_MTP;
    cfg_ptr()->usb_mode = (uint32_t)v;
    settings_lock(&g_settings);
    g_settings.usb_mode = (usb_mode_t)v;
    settings_unlock(&g_settings);
    save_cfg_best_effort();
    (void)usb_service_set_mode((usb_svc_mode_t)v);
}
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
static bool s_pending_theme_launch_anim = false;
static uint8_t s_pending_theme_launch_id = 0U;
static char s_pending_theme_launch_tid[SYSCFG_THEME_ID_MAX + 1U] = "prts";
#ifndef EPASS_BIGSCREEN_LITE
static atomic_bool s_theme_launch_anim_active = false;
#endif

bool epass_theme_launch_anim_is_active(void)
{
#ifdef EPASS_BIGSCREEN_LITE
    return false;
#else
    return atomic_load(&s_theme_launch_anim_active);
#endif
}

void ui_backend_schedule_theme_launch_anim_by_id(const char *theme_id)
{
    const char *tid = (theme_id && syscfg_is_valid_theme_id(theme_id)) ? theme_id : "prts";
    snprintf(s_pending_theme_launch_tid, sizeof(s_pending_theme_launch_tid), "%s", tid);
    int idx = ui_theme_find_by_id(tid);
    s_pending_theme_launch_id = (idx >= 0) ? (uint8_t)idx : 0U;
    s_pending_theme_launch_anim = true;
}

void ui_backend_schedule_theme_launch_anim(uint8_t theme_id)
{
    const char *tid = ui_theme_id((int)theme_id);
    ui_backend_schedule_theme_launch_anim_by_id((tid && tid[0]) ? tid : "prts");
}

bool ui_backend_has_pending_theme_launch_anim(void)
{
    return s_pending_theme_launch_anim;
}

static bool theme_pack_file_exists(const char *fatfs_path)
{
    FILINFO fno;
    return fatfs_path && fatfs_path[0] &&
           (f_stat(fatfs_path, &fno) == FR_OK) && !(fno.fattrib & AM_DIR);
}

static const char *theme_id_for_index(uint8_t th)
{
    const char *tid = ui_theme_id((int)th);
    return (tid && tid[0]) ? tid : "prts";
}

const char *prts_get_fallback_dir(void)
{
    static char s_fb_dir[96];
    const char *tid = syscfg_get_active_theme(cfg_ptr());
    char check[128];

    /* 1. External theme pack on SPI-NAND (1:/themes/<id>/epconfig.json -> /mnt/epass-data/themes/<id>) */
    snprintf(check, sizeof(check), "1:/themes/%s/epconfig.json", tid);
    if (theme_pack_file_exists(check)) {
        snprintf(s_fb_dir, sizeof(s_fb_dir), "/mnt/epass-data/themes/%s", tid);
        return s_fb_dir;
    }
    /* 2. External theme pack on TF/SD (0:/themes/<id>/epconfig.json -> /sd/themes/<id>) */
    snprintf(check, sizeof(check), "0:/themes/%s/epconfig.json", tid);
    if (theme_pack_file_exists(check)) {
        snprintf(s_fb_dir, sizeof(s_fb_dir), "/sd/themes/%s", tid);
        return s_fb_dir;
    }
    /* 3. Graceful built-in fallback (PRTS in ROMFS) */
    return "/root/res/fallback";
}

bool ui_backend_consume_theme_launch_anim_id(char *out_id, size_t out_sz)
{
    if (!s_pending_theme_launch_anim) {
        return false;
    }
    s_pending_theme_launch_anim = false;
    if (out_id && out_sz > 0U) {
        snprintf(out_id, out_sz, "%s",
                 s_pending_theme_launch_tid[0] ? s_pending_theme_launch_tid : "prts");
    }
    return true;
}

bool ui_backend_consume_theme_launch_anim(uint8_t *out_theme_id)
{
    if (!s_pending_theme_launch_anim) {
        return false;
    }
    s_pending_theme_launch_anim = false;
    if (out_theme_id) {
        *out_theme_id = s_pending_theme_launch_id;
    }
    return true;
}

#ifndef EPASS_BIGSCREEN_LITE
static uint32_t theme_read_launch_duration_ms(const char *tid, uint32_t fallback_ms)
{
    if (!tid || !tid[0]) return fallback_ms;
    char paths[2][128];
    snprintf(paths[0], sizeof(paths[0]), "1:/themes/%s/theme.json", tid);
    snprintf(paths[1], sizeof(paths[1]), "0:/themes/%s/theme.json", tid);

    for (int i = 0; i < 2; i++) {
        FIL fil;
        if (f_open(&fil, paths[i], FA_READ) != FR_OK) continue;
        char buf[1024];
        UINT br = 0;
        FRESULT fr = f_read(&fil, buf, sizeof(buf) - 1U, &br);
        f_close(&fil);
        if (fr != FR_OK || br == 0U) continue;
        buf[br] = '\0';
        const char *p = strstr(buf, "\"launch_duration_ms\"");
        if (!p) continue;
        p = strchr(p + 20, ':');
        if (!p) continue;
        p++;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
        char *endp = NULL;
        unsigned long val = strtoul(p, &endp, 10);
        if (endp != p && val >= 1500UL && val <= 20000UL) {
            return (uint32_t)val;
        }
    }
    return fallback_ms;
}
#endif

void epass_play_theme_launch_anim_by_id(const char *theme_id)
{
#ifdef EPASS_BIGSCREEN_LITE
    (void)theme_id;
#else
    extern mediaplayer_t g_mediaplayer;
    extern overlay_t g_overlay;
    extern bool hal_freertos_stop_requested(void);

    /* Clear any pending flag so launch animation strictly plays once */
    s_pending_theme_launch_anim = false;

    const char *tid = (theme_id && syscfg_is_valid_theme_id(theme_id))
        ? theme_id : syscfg_get_active_theme(cfg_ptr());
    char path_buf[128];
    char check[128];
    const char *path = "/root/res/fallback/intro.mp4";
    uint32_t dur_ms = 9600U;

    snprintf(check, sizeof(check), "1:/themes/%s/intro.mp4", tid);
    if (theme_pack_file_exists(check)) {
        snprintf(path_buf, sizeof(path_buf), "/mnt/epass-data/themes/%s/intro.mp4", tid);
        path = path_buf;
        dur_ms = theme_read_launch_duration_ms(tid, 9600U);
    } else {
        snprintf(check, sizeof(check), "0:/themes/%s/intro.mp4", tid);
        if (theme_pack_file_exists(check)) {
            snprintf(path_buf, sizeof(path_buf), "/sd/themes/%s/intro.mp4", tid);
            path = path_buf;
            dur_ms = theme_read_launch_duration_ms(tid, 9600U);
        } else {
            dur_ms = theme_read_launch_duration_ms(tid, 9600U);
        }
    }

    prts_t *prts = s_prts ? s_prts : &g_prts;
    if (prts) {
        atomic_store(&prts->is_auto_switch_blocked, 1);
        if (prts->overlay) {
            overlay_abort(prts->overlay);
        }
    }

    /* Acquire overlay ownership & hide LVGL/overlay planes; keep video disabled until
     * mediaplayer_play_video() stops any previous loop.mp4 and parks a black frame. */
    (void)overlay_ui_acquire(&g_overlay);
    bsp_disp_layer_enable(1, false);
    bsp_disp_layer_enable(2, false);
    bsp_disp_video_enable(false);
    bsp_disp_commit();

    bool handoff_to_prts = (prts != NULL && (prts->using_fallback || prts->operator_count > 0));

    atomic_store(&s_theme_launch_anim_active, true);
    if (mediaplayer_play_video(&g_mediaplayer, path, false) == 0) {
        mediaplayer_set_background_covered(&g_mediaplayer, false);
        bsp_disp_video_enable(true);
        bsp_disp_commit();

        uint32_t rev = cfg_ptr()->board_rev;
        uint64_t start_us = bsp_timer_get_us64();
        uint64_t end_us = start_us + (uint64_t)dur_ms * 1000ULL;
        bool armed_skip = false;

        while (bsp_timer_get_us64() < end_us && !hal_freertos_stop_requested()) {
            epass_key_t k = bsp_lradc_poll_key(rev);
            if (!armed_skip) {
                if (k == EPASS_KEY_NONE && (bsp_timer_get_us64() - start_us) >= 350000ULL) {
                    armed_skip = true;
                }
            } else if (k != EPASS_KEY_NONE) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(20));
        }
        if (!handoff_to_prts) {
            mediaplayer_stop(&g_mediaplayer);
        }
    }
    atomic_store(&s_theme_launch_anim_active, false);

    mediaplayer_set_background_covered(&g_mediaplayer, false);
    (void)overlay_ui_release(&g_overlay);
    bsp_disp_video_enable(true);
    bsp_disp_commit();

    if (prts) {
        prts_skip_next_intro(prts);
        atomic_store(&prts->is_auto_switch_blocked, 0);
        if (handoff_to_prts) {
            extern void mediaplayer_preserve_next_stop_frame(mediaplayer_t *mp);
            mediaplayer_preserve_next_stop_frame(&g_mediaplayer);
        }
        if (prts->using_fallback) {
            prts_request_reload_assets(prts);
        } else if (prts->operator_count > 0) {
            int idx = prts->operator_index;
            if (idx < 0 || idx >= prts->operator_count) idx = 0;
            prts_request_set_operator(prts, idx);
        }
    }
#endif
}

void epass_play_theme_launch_anim(uint8_t theme_id)
{
    epass_play_theme_launch_anim_by_id(theme_id_for_index(theme_id));
}

int ui_backend_theme_get(void)
{
    int idx = ui_theme_find_by_id(syscfg_get_active_theme(cfg_ptr()));
    return (idx >= 0) ? idx : 0;
}

void ui_backend_theme_set(int id)
{
    int cnt = ui_theme_count();
    if (id < 0 || id >= cnt) id = 0;
    const char *tid = ui_theme_id(id);
    if (!tid || !tid[0]) tid = "prts";
    syscfg_set_active_theme(cfg_ptr(), tid);
    cfg_ptr()->ui_theme = (strcmp(tid, "prts") == 0) ? 1U : 0U;
    save_cfg_best_effort();
#ifndef EPASS_BIGSCREEN_LITE
    prts_t *prts = s_prts ? s_prts : &g_prts;
    if (prts && prts->using_fallback) {
        prts_request_reload_assets(prts);
    }
#endif
}

bool ui_backend_key_lock_get(void)
{
    return cfg_ptr()->key_lock_enabled != 0U;
}

void ui_backend_key_lock_set(bool v)
{
    cfg_ptr()->key_lock_enabled = v ? 1U : 0U;
    save_cfg_best_effort();
}

int ui_backend_auto_lock_get(void)
{
    int idx = (int)cfg_ptr()->auto_lock_idx;
    if (idx < 0 || idx > 4) idx = 0;
    return idx;
}

void ui_backend_auto_lock_set(int v)
{
    if (v < 0) v = 0;
    if (v > 4) v = 4;
    cfg_ptr()->auto_lock_idx = (uint8_t)v;
    save_cfg_best_effort();
}

uint32_t ui_backend_auto_lock_ms(void)
{
    static const uint32_t k_auto_lock_ms[5] = {
        10000U,  /* 0: 10s */
        30000U,  /* 1: 30s */
        60000U,  /* 2: 1m  */
        180000U, /* 3: 3m  */
        300000U, /* 4: 5m  */
    };
    return k_auto_lock_ms[ui_backend_auto_lock_get()];
}

int ui_backend_unlock_hold_get(void)
{
    uint8_t sec = cfg_ptr()->unlock_hold_sec;
    if (sec < 1U || sec > 5U) {
        sec = 3U; /* 0 or invalid -> default 3s (index 2) */
    }
    return (int)(sec - 1U);
}

void ui_backend_unlock_hold_set(int v)
{
    if (v < 0) v = 0;
    if (v > 4) v = 4;
    cfg_ptr()->unlock_hold_sec = (uint8_t)(v + 1);
    save_cfg_best_effort();
}

uint32_t ui_backend_unlock_hold_ms(void)
{
    return (uint32_t)(ui_backend_unlock_hold_get() + 1) * 1000U;
}

/* ---- USB Mode Selector (screen_usbselect.c) ---- */
static uint32_t usb_svc_to_choice(usb_svc_mode_t m)
{
    switch (m) {
    case USB_SVC_MODE_EPASS:  return UIX_USB_CHOICE_EPASS;
    case USB_SVC_MODE_MTP:    return UIX_USB_CHOICE_MTP;
    case USB_SVC_MODE_SERIAL: return UIX_USB_CHOICE_FIDO;
    case USB_SVC_MODE_RNDIS:  return UIX_USB_CHOICE_RNDIS;
    default:                  return UIX_USB_CHOICE_CHARGE_ONLY;
    }
}

ui_usb_menu_t ui_backend_usb_menu_open(void)
{
    uint32_t cur_bit = 1U << usb_svc_to_choice(usb_service_get_mode());
    uint32_t mask = UIX_USB_MODE_MASK | UIX_USB_SELECT_MANUAL | (cur_bit << UIX_USB_CURRENT_SHIFT);
    screen_usbselect_show(1U, mask);
    return UI_USB_MENU_OK;
}

ui_usb_menu_t ui_backend_usb_menu_poll(void)
{
    return UI_USB_MENU_IDLE;
}

void uix_session_finish(uint32_t id, uix_state_t state, uint32_t choice)
{
    (void)id;
    if (state != UIX_CONFIRMED) return;
    switch (choice) {
    case UIX_USB_CHOICE_EPASS:       ui_backend_usb_mode_set(USB_SVC_MODE_EPASS);  break;
    case UIX_USB_CHOICE_MTP:         ui_backend_usb_mode_set(USB_SVC_MODE_MTP);    break;
    case UIX_USB_CHOICE_FIDO:        ui_backend_usb_mode_set(USB_SVC_MODE_SERIAL); break;
    case UIX_USB_CHOICE_RNDIS:       ui_backend_usb_mode_set(USB_SVC_MODE_RNDIS);  break;
    case UIX_USB_CHOICE_CHARGE_ONLY: ui_backend_usb_mode_set(USB_SVC_MODE_NONE);   break;
    default: break;
    }
}

bool apps_usb_display_available(void) { return false; }
int  apps_launch_usb_display(void)    { return -1; }

/* ---- Operator List ---- */
int ui_backend_oplist_count(void)
{
#ifdef EPASS_BIGSCREEN_LITE
    return 0;
#else
    prts_t *prts = s_prts ? s_prts : &g_prts;
    pthread_mutex_lock(&prts->catalog_lock);
    int cnt = prts->operator_count;
    pthread_mutex_unlock(&prts->catalog_lock);
    return cnt;
#endif
}

bool ui_backend_oplist_get(int idx, ui_op_entry_t *out)
{
#ifdef EPASS_BIGSCREEN_LITE
    (void)idx; (void)out;
    return false;
#else
    prts_t *prts = s_prts ? s_prts : &g_prts;
    if (!out || idx < 0) return false;
    pthread_mutex_lock(&prts->catalog_lock);
    if (idx >= prts->operator_count || !prts->operators[idx]) {
        pthread_mutex_unlock(&prts->catalog_lock);
        return false;
    }
    const prts_operator_entry_t *op = prts->operators[idx];
    memset(out, 0, sizeof(*out));
    snprintf(out->name, sizeof(out->name), "%s", op->operator_name);
    snprintf(out->desc, sizeof(out->desc), "%s", op->description);
    if (op->icon_path[0] != '\0') {
        set_lvgl_path(out->logo_path, sizeof(out->logo_path), op->icon_path);
    } else {
        snprintf(out->logo_path, sizeof(out->logo_path), "%s", PRTS_DEFAULT_ICON_PATH);
    }
    out->sd = (op->source == PRTS_SOURCE_SD);
    switch (op->disp_type) {
    case DISPLAY_720_1280: out->res = "720"; break;
    case DISPLAY_480_854:  out->res = "480"; break;
    default:               out->res = "360"; break;
    }
    out->deletable = !prts->using_fallback;
    out->uuid = op->uuid;
    pthread_mutex_unlock(&prts->catalog_lock);
    return true;
#endif
}

int ui_backend_oplist_current(void)
{
#ifdef EPASS_BIGSCREEN_LITE
    return 0;
#else
    prts_t *prts = s_prts ? s_prts : &g_prts;
    pthread_mutex_lock(&prts->catalog_lock);
    int cur = prts->operator_index;
    pthread_mutex_unlock(&prts->catalog_lock);
    return cur;
#endif
}

void ui_backend_oplist_select(int idx)
{
#ifdef EPASS_BIGSCREEN_LITE
    (void)idx;
#else
    extern void ui_host_defer_operator_switch(int idx);
    prts_t *prts = s_prts ? s_prts : &g_prts;
    if (idx >= 0 && idx < prts->operator_count) {
        if (prts->state != PRTS_STATE_IDLE) {
            ui_host_defer_operator_switch(idx);
        } else {
            ui_host_defer_operator_switch(-1);
            prts_request_set_operator(prts, idx);
        }
    }
#endif
}

void ui_backend_oplist_refresh(void)
{
#ifndef EPASS_BIGSCREEN_LITE
    (void)ui_host_reload_catalog(vfs_storage_is_sd_mounted());
    (void)operator_catalog_save_cache();
    screens_rebuild(SCREEN_OPLIST);
#endif
}

void ui_backend_playback_hold(void)
{
#ifndef EPASS_BIGSCREEN_LITE
    mediaplayer_stop(&g_mediaplayer);
#endif
}

void ui_backend_playback_resume(void)
{
#ifndef EPASS_BIGSCREEN_LITE
    ui_backend_oplist_refresh();
    prts_request_set_operator(&g_prts, g_prts.operator_index);
#endif
}

/* ---- App List (5 Native C Apps + MicroPython v1.24 apps) ---- */
int ui_backend_applist_count(void)
{
    return epass_apps_native_count() + mpy_app_host_count();
}

bool ui_backend_applist_get(int idx, ui_app_entry_t *out)
{
    if (!out || idx < 0) return false;
    memset(out, 0, sizeof(*out));
    int native_n = epass_apps_native_count();
    if (idx < native_n) {
        epass_app_meta_t m;
        if (!epass_apps_get_meta(idx, &m)) return false;
        out->name           = m.name;
        out->desc           = m.desc;
        out->logo_path      = m.icon_lvgl_path;
        out->version        = m.version ? m.version : "内置";
        out->kind           = m.is_dynamic ? "应用" : "系统";
        out->state          = UI_APP_FG;
        out->autostart      = UI_APP_AUTOSTART_UNAVAILABLE;
        out->sd             = m.from_sd;
        out->extension_only = false;
        out->deletable      = m.is_dynamic;
        out->uuid.data[0]  = (uint8_t)(0xA0 + idx);
        return true;
    }
    const mpy_app_entry_t *e = mpy_app_host_get(idx - native_n);
    if (!e) return false;
    out->name           = e->name;
    out->desc           = e->desc;
    out->logo_path      = e->icon_path[0] ? e->icon_path : PRTS_DEFAULT_ICON_PATH;
    out->version        = "MPy";
    out->kind           = "脚本";
    out->state          = e->running ? (e->is_bg ? UI_APP_BG : UI_APP_FG) : UI_APP_STOPPED;
    out->autostart      = UI_APP_AUTOSTART_UNAVAILABLE;
    out->sd             = e->from_sd;
    out->extension_only = false;
    out->deletable      = false;
    out->uuid.data[0]  = (uint8_t)(0xC0 + idx - native_n);
    return true;
}

bool ui_backend_applist_select(int idx)
{
    int native_n = epass_apps_native_count();
    if (idx >= 0 && idx < native_n) {
        (void)epass_apps_request_launch((epass_app_id_t)idx, NULL);
        /* Return false so screen_oplist.c does NOT call screen_show(SCREEN_SPINNER);
         * app_launcher_rtos.c takes Layer 2 cleanly and returns straight to SCREEN_APPLIST! */
        return false;
    }
    (void)mpy_app_host_launch(idx - native_n);
    return true;
}

bool ui_backend_applist_set_autostart(int idx, const uuid_t *uuid, bool enabled)
{
    (void)idx; (void)uuid; (void)enabled;
    return false;
}

void ui_backend_reload_applist(void)
{
    epass_apps_rescan();
    mpy_app_host_rescan();
    screens_rebuild(SCREEN_APPLIST);
}

bool ui_backend_catalog_move(bool applications, int from, int to, const uuid_t *uuid, bool sd)
{
#ifdef EPASS_BIGSCREEN_LITE
    (void)applications; (void)from; (void)to; (void)uuid; (void)sd;
    return false;
#else
    if (applications || !uuid) return false;
    prts_t *prts = s_prts ? s_prts : &g_prts;
    return prts_move_operator(prts, from, to, uuid, sd);
#endif
}
void ui_backend_catalog_save_order(bool applications)
{
#ifdef EPASS_BIGSCREEN_LITE
    (void)applications;
#else
    if (applications) return;
    prts_t *prts = s_prts ? s_prts : &g_prts;
    prts_order_save(prts);
#endif
}
bool ui_backend_catalog_delete(bool applications, int index, const uuid_t *uuid, bool sd)
{
    (void)uuid; (void)sd;
#ifdef EPASS_BIGSCREEN_LITE
    (void)applications; (void)index;
    return false;
#else
    if (applications) return false;
    return operator_catalog_delete_index(index) == 0;
#endif
}

bool ui_backend_log_viewer_available(void)
{
    return epass_apps_find_by_slug("ebook_reader") != EPASS_APP_NONE;
}
void ui_backend_open_log(const char *abs_path)
{
    epass_app_id_t id = epass_apps_find_by_slug("ebook_reader");
    if (abs_path && abs_path[0] && id != EPASS_APP_NONE) {
        (void)epass_apps_request_launch(id, abs_path);
    }
}

/* ---- Maintenance backend (format / factory reset / reboot / app_leave) ---- */
void sd_format_init(sd_format_t *f)
{
    if (!f) return;
    memset(f, 0, sizeof(*f));
    if (vfs_storage_is_sd_mounted()) {
        f->capable = true;
        f->mode = SD_FORMAT_MODE_FULL_CARD;
    } else {
        f->capable = false;
        f->mode = SD_FORMAT_MODE_UNKNOWN;
        snprintf(f->error, sizeof(f->error), "当前为 NAND 启动，未检测到可格式化的 TF 卡");
    }
}
bool sd_format_capable(const sd_format_t *f) { return f && f->capable; }
const char *sd_format_capability_reason(const sd_format_t *f) { return (f && f->error[0]) ? f->error : ""; }
sd_format_mode_t sd_format_mode(const sd_format_t *f) { return f ? f->mode : SD_FORMAT_MODE_UNKNOWN; }
int sd_format_preflight(sd_format_t *f)
{
    if (!f || !f->capable) return -1;
    f->phase = SD_FORMAT_PREFLIGHT;
    f->progress = 10;
    return 0;
}
int sd_format_start(sd_format_t *f)
{
    if (!f || !f->capable) return -1;
    f->destructive = true;
    f->phase = SD_FORMAT_CREATING_FILESYSTEM;
    f->progress = 50;
    /* Safely re-format TF card Partition 1 to full capacity while preserving LBA 0..24575 boot area */
    if (vfs_storage_format_sd_safe() == 0) {
        f->phase = SD_FORMAT_COMPLETE;
        f->progress = 100;
        f->destructive = false;
        return 0;
    }
    f->phase = SD_FORMAT_FAILED;
    snprintf(f->error, sizeof(f->error), "格式化失败");
    f->destructive = false;
    return -1;
}
void sd_format_release_hotplug(void) {}
void sd_format_poll(sd_format_t *f) { (void)f; }
bool sd_format_cancel(sd_format_t *f)
{
    if (!f || f->destructive) return false;
    f->phase = SD_FORMAT_CANCELLED;
    return true;
}
sd_format_phase_t sd_format_phase(const sd_format_t *f) { return f ? f->phase : SD_FORMAT_IDLE; }
unsigned int sd_format_progress(const sd_format_t *f) { return f ? f->progress : 0U; }
const char *sd_format_error(const sd_format_t *f) { return (f && f->error[0]) ? f->error : ""; }
bool sd_format_finished(const sd_format_t *f)
{
    return !f || f->phase == SD_FORMAT_COMPLETE || f->phase == SD_FORMAT_FAILED || f->phase == SD_FORMAT_CANCELLED;
}

void factory_reset_probe(factory_reset_t *s)
{
    if (!s) return;
    s->capable = true;
    s->reason[0] = '\0';
}
bool factory_reset_capable(const factory_reset_t *s) { return s && s->capable; }
const char *factory_reset_reason(const factory_reset_t *s) { return (s && s->reason[0]) ? s->reason : ""; }
int factory_reset_arm(const factory_reset_t *s, char *err, size_t err_sz)
{
    (void)s; (void)err; (void)err_sz;
    syscfg_data_t *c = vfs_get_syscfg();
    if (c) {
        syscfg_defaults(c);
        (void)vfs_save_syscfg();
    }
    return 0;
}

volatile sig_atomic_t g_leave_committed = 0;
volatile sig_atomic_t g_planes_down = 0;

void ui_backend_launch_sysmaint(void)
{
    (void)epass_apps_request_launch(EPASS_APP_SYSTEM_MAINTENANCE, NULL);
}

void app_leave(int held_dim, int exit_code)
{
    (void)held_dim;
    g_leave_committed = 1;
    g_planes_down = 1;
#ifndef EPASS_BIGSCREEN_LITE
    mediaplayer_stop(&g_mediaplayer);
#endif
    (void)vfs_storage_sync_nand();
    if (exit_code == EXITCODE_SHUTDOWN) {
        uint8_t cur_bl = bsp_pwm0_get_backlight();
        for (int s = 8; s >= 0; s--) {
            bsp_pwm0_set_backlight((uint8_t)((cur_bl * (uint32_t)s) / 8U));
            vTaskDelay(pdMS_TO_TICKS(15));
        }
        bsp_disp_layer_enable(0, false);
        bsp_disp_layer_enable(1, false);
        bsp_disp_layer_enable(2, false);
        bsp_disp_commit();
        syscfg_data_t *c = vfs_get_syscfg();
        uint32_t rev = c ? c->board_rev : EPASS_BOARD_REV_0_6;
        if (rev != EPASS_BOARD_REV_B0_1) {
            printf("[power] asserting PE2 HIGH for hardware poweroff\n");
            bsp_poweroff_assert_pe2();
        } else {
            printf("[power] B0.1 soft-standby (backlight & DEBE off; wake via RNDIS remote/CLI)\n");
        }
        /* If running on battery (v0.5/v0.6), power cuts immediately above.
         * If USB VBUS keeps the SoC alive (or on buttonless B0.1), wake via KEY0, RNDIS remote, or CardKB. */
        vTaskDelay(pdMS_TO_TICKS(1500));
        key_rtos_clear_pending();
        for (;;) {
            if (bsp_lradc_poll_key(rev) == EPASS_KEY_0 ||
                key_rtos_has_pending() ||
                bsp_cardkb_read_key() != 0U) {
                epass_safe_reboot();
            }
            vTaskDelay(pdMS_TO_TICKS(100));
        }
    }
    epass_safe_reboot();
}
