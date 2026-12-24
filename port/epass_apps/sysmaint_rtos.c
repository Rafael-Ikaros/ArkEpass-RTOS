/*
 * FreeRTOS system backend for upstream system_maintenance app.
 * Connects boot_config directly to ArkEPass FreeRTOS A/B syscfg,
 * sd_format to FatFs f_mkfs on SD/NAND, and factory_reset to syscfg defaults.
 */

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bsp_ccu.h"
#include "bsp_mmc.h"
#include "bsp_spinand.h"
#include "ff.h"
#include "syscfg.h"
#include "vfs_storage.h"

#include "applications/system_maintenance/src/system/boot_config.h"
#include "applications/system_maintenance/src/system/boot_source.h"
#include "applications/system_maintenance/src/system/factory_reset.h"
#include "applications/system_maintenance/src/system/fido_store.h"
#include "applications/system_maintenance/src/system/sd_format.h"
#include "applications/system_maintenance/src/system/system_info.h"

/* ---- system_info ---- */

void system_info_init(system_info_t *info)
{
    if (!info) return;
    memset(info, 0, sizeof(*info));
}

int system_info_parse_os_release(const char *text, system_info_t *info)
{
    (void)text;
    return system_info_load(info);
}

int system_info_load(system_info_t *info)
{
    if (!info) return -1;
    memset(info, 0, sizeof(*info));
    snprintf(info->name, sizeof(info->name), "ArkEPass FreeRTOS");
    snprintf(info->version, sizeof(info->version), "FreeRTOS-11.3.3 (Phase B)");
    snprintf(info->buildroot, sizeof(info->buildroot), "F1C200s @ %lu MHz",
             (unsigned long)(bsp_ccu_get_cpu_hz() / 1000000UL));
    return 0;
}

/* ---- boot_source ---- */

boot_source_t boot_source_from_cmdline(const char *cmdline)
{
    return (cmdline && strstr(cmdline, "mmcblk")) ? BOOT_SOURCE_SD : BOOT_SOURCE_NAND;
}

bool boot_source_path_is_on_sd(const char *path)
{
    return path && strncmp(path, "/sd", 3) == 0;
}

const char *boot_source_name(boot_source_t source)
{
    switch (source) {
    case BOOT_SOURCE_NAND: return "SPI-NAND";
    case BOOT_SOURCE_SD:   return "SD Card";
    default:               return "Unknown";
    }
}

int boot_source_probe(boot_source_probe_t *result, char *error, size_t error_size)
{
    if (error && error_size) error[0] = '\0';
    if (!result) return -1;
    memset(result, 0, sizeof(*result));
    result->source = (bsp_spinand_get_info() != NULL) ? BOOT_SOURCE_NAND : BOOT_SOURCE_SD;
    return 0;
}

/* ---- boot_config (backed by persistent A/B syscfg) ---- */

void boot_config_init(boot_config_t *c)
{
    if (c) memset(c, 0, sizeof(*c));
}

const char *boot_config_get(const boot_config_t *c, const char *key)
{
    if (!c || !key) return NULL;
    for (size_t i = 0; i < c->entry_count; i++) {
        if (strcmp(c->entries[i].key, key) == 0) {
            return c->entries[i].value;
        }
    }
    return NULL;
}

int boot_config_set(boot_config_t *c, const char *key, const char *value)
{
    if (!c || !key || !value) return -1;
    for (size_t i = 0; i < c->entry_count; i++) {
        if (strcmp(c->entries[i].key, key) == 0) {
            snprintf(c->entries[i].value, sizeof(c->entries[i].value), "%s", value);
            goto sync_fields;
        }
    }
    if (c->entry_count >= BOOT_CONFIG_MAX_ENTRIES) return -1;
    snprintf(c->entries[c->entry_count].key, sizeof(c->entries[0].key), "%s", key);
    snprintf(c->entries[c->entry_count].value, sizeof(c->entries[0].value), "%s", value);
    c->entry_count++;

sync_fields:
    if (strcmp(key, "device_rev") == 0) {
        snprintf(c->device_rev, sizeof(c->device_rev), "%s", value);
    } else if (strcmp(key, "screen") == 0) {
        snprintf(c->screen, sizeof(c->screen), "%s", value);
    }
    return 0;
}

int boot_config_remove(boot_config_t *c, const char *key)
{
    if (!c || !key) return -1;
    for (size_t i = 0; i < c->entry_count; i++) {
        if (strcmp(c->entries[i].key, key) == 0) {
            memmove(&c->entries[i], &c->entries[i + 1],
                    (c->entry_count - i - 1U) * sizeof(c->entries[0]));
            c->entry_count--;
            return 0;
        }
    }
    return -1;
}

int boot_config_load(boot_config_t *c, char *error, size_t error_size)
{
    if (error && error_size) error[0] = '\0';
    if (!c) return -1;
    boot_config_init(c);

    syscfg_data_t *cfg = vfs_get_syscfg();
    const char *rev = cfg ? syscfg_board_rev_name(cfg->board_rev) : "0.6";
    const char *scr = cfg ? syscfg_screen_name(cfg->screen_type) : "laowu";
    boot_config_set(c, "device_rev", rev);
    boot_config_set(c, "screen", scr);
    boot_config_set(c, "interfaces", "");
    boot_config_set(c, "extensions", "");

    c->backend = BOOT_CONFIG_BACKEND_MTD;
    c->can_write = true;
    snprintf(c->device_path, sizeof(c->device_path), "syscfg A/B");
    snprintf(c->write_reason, sizeof(c->write_reason), "可写入 syscfg A/B 持久配置");
    return 0;
}

int boot_config_save(boot_config_t *c, char *error, size_t error_size)
{
    if (error && error_size) error[0] = '\0';
    syscfg_data_t *cfg = vfs_get_syscfg();
    if (!c || !cfg) {
        if (error && error_size) snprintf(error, error_size, "syscfg 不可用");
        return -1;
    }

    if (strcmp(c->device_rev, "0.2") == 0) cfg->board_rev = EPASS_BOARD_REV_0_2;
    else if (strcmp(c->device_rev, "0.3") == 0) cfg->board_rev = EPASS_BOARD_REV_0_3;
    else if (strcmp(c->device_rev, "0.5") == 0) cfg->board_rev = EPASS_BOARD_REV_0_5;
    else if (strcmp(c->device_rev, "0.6") == 0) cfg->board_rev = EPASS_BOARD_REV_0_6;

    if (strcmp(c->screen, "laowu") == 0) cfg->screen_type = EPASS_SCREEN_LAOWU;
    else if (strcmp(c->screen, "hsd") == 0) cfg->screen_type = EPASS_SCREEN_HSD;
    else if (strcmp(c->screen, "boe") == 0) cfg->screen_type = EPASS_SCREEN_BOE;
    else if (strcmp(c->screen, "boe_035") == 0) cfg->screen_type = EPASS_SCREEN_BOE_035;
    else if (strcmp(c->screen, "hsd_nv3052") == 0) cfg->screen_type = EPASS_SCREEN_HSD_NV3052;
    else if (strcmp(c->screen, "hg4274") == 0 || strcmp(c->screen, "hg4274_fix") == 0) cfg->screen_type = EPASS_SCREEN_HG4274;
    cfg->swap_br = syscfg_default_swap_br(cfg->screen_type);

    if (vfs_save_syscfg() != 0) {
        if (error && error_size) snprintf(error, error_size, "写入 syscfg 失败");
        return -1;
    }
    return 0;
}

bool boot_config_can_write(const boot_config_t *c) { return c && c->can_write; }
const char *boot_config_write_reason(const boot_config_t *c) { return c ? c->write_reason : ""; }
boot_config_backend_t boot_config_backend(const boot_config_t *c) { return c ? c->backend : BOOT_CONFIG_BACKEND_NONE; }
const char *boot_config_backend_name(boot_config_backend_t b)
{
    switch (b) {
    case BOOT_CONFIG_BACKEND_MTD:     return "SPI-NAND syscfg";
    case BOOT_CONFIG_BACKEND_SD_FILE: return "SD env";
    default:                          return "未知";
    }
}

bool boot_config_tokens_contains(const boot_config_tokens_t *tokens, const char *value)
{
    if (!tokens || !value) return false;
    for (size_t i = 0; i < tokens->count; i++) {
        if (strcmp(tokens->values[i], value) == 0) return true;
    }
    return false;
}

/* ---- factory_reset (resets persistent syscfg A/B to defaults) ---- */

bool factory_reset_root_is_overlay(const char *mountinfo) { (void)mountinfo; return true; }

void factory_reset_probe(factory_reset_t *st)
{
    if (!st) return;
    st->capable = true;
    snprintf(st->reason, sizeof(st->reason), "重置 syscfg 为默认配置并重启");
}

bool factory_reset_capable(const factory_reset_t *st) { return st && st->capable; }
const char *factory_reset_reason(const factory_reset_t *st) { return st ? st->reason : ""; }

int factory_reset_arm(const factory_reset_t *st, char *error, size_t error_size)
{
    (void)st;
    syscfg_data_t *cfg = vfs_get_syscfg();
    if (!cfg) {
        if (error && error_size) snprintf(error, error_size, "syscfg 未就绪");
        return -1;
    }
    syscfg_defaults(cfg);
    if (vfs_save_syscfg() != 0) {
        if (error && error_size) snprintf(error, error_size, "保存默认配置失败");
        return -1;
    }
    return 0;
}

/* ---- sd_format (formats inserted TF card via FatFs f_mkfs) ---- */

void sd_format_init(sd_format_t *f)
{
    if (!f) return;
    memset(f, 0, sizeof(*f));
    f->phase = SD_FORMAT_IDLE;
    const mmc_card_info_t *ci = bsp_mmc_get_info();
    if (ci && ci->sector_count > 0U) {
        f->capable = true;
        f->mode = SD_FORMAT_MODE_FULL_CARD;
    } else {
        f->capable = false;
        f->mode = SD_FORMAT_MODE_UNKNOWN;
        snprintf(f->error, sizeof(f->error), "未检测到 TF 卡");
    }
}

bool sd_format_capable(const sd_format_t *f) { return f && f->capable; }
const char *sd_format_capability_reason(const sd_format_t *f)
{
    return (f && f->error[0]) ? f->error : "TF 卡就绪";
}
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
    f->phase = SD_FORMAT_CREATING_FILESYSTEM;
    f->progress = 40;
    return 0;
}

void sd_format_poll(sd_format_t *f)
{
    if (!f || f->phase != SD_FORMAT_CREATING_FILESYSTEM) return;
    static uint8_t s_work[4096];
    MKFS_PARM opt = { FM_ANY | FM_SFD, 0, 0, 0, 0 };
    FRESULT fr = f_mkfs("0:", &opt, s_work, sizeof(s_work));
    if (fr != FR_OK) {
        f->phase = SD_FORMAT_FAILED;
        snprintf(f->error, sizeof(f->error), "FatFs 格式化失败 (FR=%d)", (int)fr);
        return;
    }
    (void)vfs_storage_mount_sd();
    f_mkdir("0:/assets");
    f_mkdir("0:/apps");
    f_mkdir("0:/dispimg");
    f->progress = 100;
    f->phase = SD_FORMAT_COMPLETE;
}

bool sd_format_cancel(sd_format_t *f)
{
    if (!f) return false;
    f->phase = SD_FORMAT_CANCELLED;
    return true;
}

sd_format_phase_t sd_format_phase(const sd_format_t *f) { return f ? f->phase : SD_FORMAT_IDLE; }
unsigned int sd_format_progress(const sd_format_t *f) { return f ? f->progress : 0; }
const char *sd_format_error(const sd_format_t *f) { return f ? f->error : ""; }
bool sd_format_finished(const sd_format_t *f)
{
    return f && (f->phase == SD_FORMAT_COMPLETE ||
                 f->phase == SD_FORMAT_FAILED ||
                 f->phase == SD_FORMAT_CANCELLED);
}

/* ---- fido_store (not enabled in FreeRTOS v1, returns empty cleanly) ---- */

int fido_store_list(const char *dir, fido_store_key_t **keys)
{
    (void)dir;
    if (keys) *keys = NULL;
    return 0;
}

int fido_store_delete(const char *dir, const fido_store_key_t *key, char *err, size_t sz)
{
    (void)dir; (void)key;
    if (err && sz) snprintf(err, sz, "FreeRTOS 固件未启用 FIDO");
    return -1;
}

int fido_store_export(const char *dir, const char *tar_path, char *err, size_t sz)
{
    (void)dir; (void)tar_path;
    if (err && sz) snprintf(err, sz, "FreeRTOS 固件未启用 FIDO");
    return -1;
}

int fido_store_import(const char *dir, const char *tar_path, char *err, size_t sz)
{
    (void)dir; (void)tar_path;
    if (err && sz) snprintf(err, sz, "FreeRTOS 固件未启用 FIDO");
    return -1;
}
