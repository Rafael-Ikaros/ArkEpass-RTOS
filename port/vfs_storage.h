#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "ff.h"
#include "nand_dhara.h"
#include "syscfg.h"

typedef struct {
    bool sd_mounted;
    bool nand_mounted;
    bool nand_read_only;
    uint32_t sd_total_kib;
    uint32_t sd_free_kib;
    uint32_t nand_total_kib;
    uint32_t nand_free_kib;
} vfs_status_t;

int  vfs_storage_init(bool nand_read_only);
int  vfs_storage_mount_sd(void);
int  vfs_storage_auto_expand_sd(void);
int  vfs_storage_format_sd_safe(void);
int  vfs_storage_mount_nand(bool mkfs_if_empty);
int  vfs_storage_format_nand_force(void);
bool vfs_storage_is_sd_mounted(void);
bool vfs_storage_is_nand_mounted(void);
bool vfs_storage_is_nand_read_only(void);
const char *vfs_storage_active_data_drive(void);
bool vfs_storage_is_nand_format_blocked(void);
bool vfs_nand_should_auto_mkfs(bool dhara_resumed, bool data_blank);
void vfs_storage_invalidate_free_cache(void);
void vfs_storage_get_status(vfs_status_t *st);
void vfs_format_kib(uint32_t kib, char *out, size_t out_sz);
void vfs_format_kib_pair(uint32_t a_kib, uint32_t b_kib, char *out, size_t out_sz);
bool vfs_resolve_path(const char *logical_path, char *out_fatfs_path, size_t out_sz);
syscfg_data_t *vfs_get_syscfg(void);
int  vfs_save_syscfg(void);
int  vfs_storage_sync_nand(void);
void epass_safe_reboot(void);
nand_dhara_dev_t *vfs_get_nand_dhara(void);
