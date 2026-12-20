#include <stdio.h>
#include <string.h>
#include "vfs_storage.h"
#include "diskio_rtos.h"
#include "epass_fw_header.h"

#ifndef EPASS_HOST_TEST
#include "FreeRTOS.h"
#include "task.h"
#include "boot_splash.h"
#include "bsp_mmc.h"
#include "bsp_spinand.h"
#include "bsp_timer.h"
#include "bsp_wdt.h"
#include "diskio.h"
#else
#include "diskio.h"
#endif

static FATFS s_fs_sd;
static FATFS s_fs_nand;
static nand_dhara_dev_t s_nand_dhara;
static bool s_sd_mounted = false;
static bool s_nand_mounted = false;
static bool s_nand_ro = true;
static syscfg_data_t s_syscfg;

static bool     s_free_cache_valid = false;
#ifndef EPASS_HOST_TEST
static uint64_t s_free_cache_us = 0ULL;
static uint32_t s_sd_total_kib_cached = 0U;
static uint32_t s_sd_free_kib_cached = 0U;
static uint32_t s_nand_total_kib_cached = 0U;
static uint32_t s_nand_free_kib_cached = 0U;
#endif

bool vfs_storage_is_sd_mounted(void)     { return s_sd_mounted; }
bool vfs_storage_is_nand_mounted(void)   { return s_nand_mounted; }
bool vfs_storage_is_nand_read_only(void) { return s_nand_ro; }

void vfs_storage_invalidate_free_cache(void)
{
    s_free_cache_valid = false;
}

#ifndef EPASS_HOST_TEST
static uint32_t sd_sector_count_cb(void)
{
    const mmc_card_info_t *info = bsp_mmc_get_info();
    return info ? info->sector_count : 0U;
}

static int spinand_is_bad_cb(void *ctx, uint32_t phys_block)
{
    (void)ctx;
    return bsp_spinand_is_bad_block(phys_block);
}

static void spinand_mark_bad_cb(void *ctx, uint32_t phys_block)
{
    (void)ctx;
    (void)bsp_spinand_mark_bad_block(phys_block);
}

static int spinand_erase_cb(void *ctx, uint32_t phys_block)
{
    (void)ctx;
    return bsp_spinand_erase_block(phys_block);
}

static int spinand_prog_cb(void *ctx, uint32_t phys_page, const uint8_t *data)
{
    (void)ctx;
    const spinand_info_t *info = bsp_spinand_get_info();
    return bsp_spinand_program_page(phys_page, 0, data, info ? info->page_size : 2048U);
}

static int spinand_read_cb(void *ctx, uint32_t phys_page, size_t offset, size_t len, uint8_t *data)
{
    (void)ctx;
    return bsp_spinand_read_page(phys_page, (uint32_t)offset, data, len, NULL);
}
#endif

static int fatfs_syscfg_read(void *ctx, int slot, void *buf, size_t len)
{
    const char *drive = (const char *)ctx;
    char path[48];
    FIL fil;
    UINT br = 0;

    snprintf(path, sizeof(path), "%s/epass_cfg_%c.bin", drive, slot == 0 ? 'a' : 'b');
    if (f_open(&fil, path, FA_READ) != FR_OK) {
        return -1;
    }
    FRESULT fr = f_read(&fil, buf, (UINT)len, &br);
    f_close(&fil);
    return (fr == FR_OK && br == len) ? 0 : -1;
}

static int fatfs_syscfg_write(void *ctx, int slot, const void *buf, size_t len)
{
    const char *drive = (const char *)ctx;
    char path[48];
    FIL fil;
    UINT bw = 0;

    snprintf(path, sizeof(path), "%s/epass_cfg_%c.bin", drive, slot == 0 ? 'a' : 'b');
    if (f_open(&fil, path, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK) {
        return -1;
    }
    FRESULT fr = f_write(&fil, buf, (UINT)len, &bw);
    f_sync(&fil);
    f_close(&fil);
    if (drive && drive[0] == '1') {
        (void)vfs_storage_sync_nand();
    }
    return (fr == FR_OK && bw == len) ? 0 : -1;
}

static const char *active_cfg_drive(void)
{
    if (s_nand_mounted && !s_nand_ro) {
        return "1:";
    }
    if (s_sd_mounted) {
        return "0:";
    }
    if (s_nand_mounted) {
        return "1:";
    }
    return NULL;
}

int vfs_storage_mount_sd(void)
{
#ifndef EPASS_HOST_TEST
    if (bsp_mmc_init() != 0) {
        s_sd_mounted = false;
        return -1;
    }
    static const diskio_sd_ops_t ops = {
        .read_blocks = bsp_mmc_read_blocks,
        .write_blocks = bsp_mmc_write_blocks,
        .is_present = bsp_mmc_is_present,
        .sector_count = sd_sector_count_cb,
    };
    diskio_rtos_bind_sd(&ops);
#endif
    FRESULT fr = f_mount(&s_fs_sd, "0:", 1);
    if (fr == FR_OK) {
        s_sd_mounted = true;
        s_free_cache_valid = false;
        (void)f_mkdir("0:/assets");
        (void)f_mkdir("0:/apps");
        (void)f_mkdir("0:/dispimg");
        (void)f_mkdir("0:/import-log");
        (void)f_mkdir("0:/boot-animation");
        (void)f_mkdir("0:/themes");
        (void)f_mkdir("0:/update");
#ifndef EPASS_HOST_TEST
        boot_splash_ensure_readme("0:");
        printf("[vfs] SD card mounted cleanly (0:)\n");
#endif
        return 0;
    }
#ifndef EPASS_HOST_TEST
    printf("[vfs] SD f_mount failed (fr=%d)\n", (int)fr);
#endif
    s_sd_mounted = false;
    return -2;
}

int vfs_storage_mount_nand(bool mkfs_if_empty)
{
#ifndef EPASS_HOST_TEST
    const spinand_info_t *info;
    int nand_rc = bsp_spinand_init(s_nand_ro);
    if (nand_rc != 0) {
        printf("[vfs] SPI-NAND probe failed (rc=%d)\n", nand_rc);
        s_nand_mounted = false;
        return -1;
    }
    info = bsp_spinand_get_info();
    if (!info || info->num_blocks <= EPASS_NAND_DATA_START_BLOCK) {
        return -2;
    }
    nand_raw_ops_t ops = {
        .page_size = info->page_size,
        .pages_per_block = info->pages_per_block,
        .start_block = EPASS_NAND_DATA_START_BLOCK,
        .num_blocks = info->num_blocks - EPASS_NAND_DATA_START_BLOCK,
        .read_only = s_nand_ro,
        .is_bad = spinand_is_bad_cb,
        .mark_bad = spinand_mark_bad_cb,
        .erase = spinand_erase_cb,
        .prog = spinand_prog_cb,
        .read = spinand_read_cb,
        .ctx = NULL,
    };
    if (nand_dhara_init(&s_nand_dhara, &ops, 4U) != 0) {
        return -3;
    }
    diskio_rtos_bind_nand(&s_nand_dhara);
#endif
    if (f_mount(&s_fs_nand, "1:", 1) == FR_OK) {
        s_nand_mounted = true;
        s_free_cache_valid = false;
        if (!s_nand_ro) {
            (void)f_mkdir("1:/assets");
            (void)f_mkdir("1:/apps");
            (void)f_mkdir("1:/dispimg");
            (void)f_mkdir("1:/import-log");
            (void)f_mkdir("1:/boot-animation");
            (void)f_mkdir("1:/themes");
            (void)f_mkdir("1:/update");
#ifndef EPASS_HOST_TEST
            boot_splash_ensure_readme("1:");
#endif
            dhara_error_t derr = DHARA_E_NONE;
            (void)nand_dhara_sync(&s_nand_dhara, &derr);
        }
        return 0;
    }
    if (mkfs_if_empty && !s_nand_ro) {
        static uint8_t s_mkfs_work[4096];
        printf("[vfs] Formatting SPI-NAND DHARA volume (start_block=%u) as FAT...\n",
               (unsigned)EPASS_NAND_DATA_START_BLOCK);
        MKFS_PARM opt = { FM_ANY | FM_SFD, 0, 0, 0, 0 };
        FRESULT fr = f_mkfs("1:", &opt, s_mkfs_work, sizeof(s_mkfs_work));
#ifndef EPASS_HOST_TEST
        if (fr != FR_OK) {
            /* Stale UBIFS or shifted-partition DHARA journal pages can cause FR_DISK_ERR:
             * cleanly erase all non-bad blocks in the data partition and re-init DHARA once. */
            printf("[vfs] f_mkfs failed (fr=%d) -> wiping stale data blocks %u..%u & retrying...\n",
                   (int)fr, (unsigned)EPASS_NAND_DATA_START_BLOCK, (unsigned)(info->num_blocks - 1U));
            for (uint32_t blk = EPASS_NAND_DATA_START_BLOCK; blk < info->num_blocks; blk++) {
                if (!bsp_spinand_is_bad_block(blk)) {
                    (void)bsp_spinand_erase_block(blk);
                }
            }
            nand_dhara_deinit(&s_nand_dhara);
            if (nand_dhara_init(&s_nand_dhara, &ops, 4U) == 0) {
                diskio_rtos_bind_nand(&s_nand_dhara);
                fr = f_mkfs("1:", &opt, s_mkfs_work, sizeof(s_mkfs_work));
            }
        }
#endif
        if (fr == FR_OK && f_mount(&s_fs_nand, "1:", 1) == FR_OK) {
            (void)f_setlabel("1:EPASS-NAND");
            (void)f_mkdir("1:/assets");
            (void)f_mkdir("1:/apps");
            (void)f_mkdir("1:/dispimg");
            (void)f_mkdir("1:/import-log");
            (void)f_mkdir("1:/boot-animation");
            (void)f_mkdir("1:/themes");
            (void)f_mkdir("1:/update");
#ifndef EPASS_HOST_TEST
            boot_splash_ensure_readme("1:");
#endif
            dhara_error_t derr = DHARA_E_NONE;
            (void)nand_dhara_sync(&s_nand_dhara, &derr);
            s_nand_mounted = true;
            printf("[vfs] SPI-NAND FAT formatted and mounted cleanly!\n");
            return 0;
        }
        printf("[vfs] SPI-NAND f_mkfs failed (fr=%d)\n", (int)fr);
    }
    s_nand_mounted = false;
    return -4;
}

int vfs_storage_init(bool nand_read_only)
{
    s_nand_ro = nand_read_only;
    syscfg_defaults(&s_syscfg);

    (void)vfs_storage_mount_sd();
#ifndef EPASS_HOST_TEST
    /* Only attempt DHARA mount on NAND when writes are enabled or a DHARA map already exists */
    if (!nand_read_only) {
        (void)vfs_storage_mount_nand(true);
    } else {
        (void)bsp_spinand_init(true);
    }
#endif

    const char *cfg_drv = active_cfg_drive();
    if (cfg_drv != NULL) {
        syscfg_backend_t be = {
            .read_slot = fatfs_syscfg_read,
            .write_slot = fatfs_syscfg_write,
            .ctx = (void *)cfg_drv,
        };
        (void)syscfg_load(&be, &s_syscfg);
    }
    return 0;
}

void vfs_storage_get_status(vfs_status_t *st)
{
    DWORD fre_clust = 0;
    FATFS *fs = NULL;

    if (!st) {
        return;
    }
    memset(st, 0, sizeof(*st));
    st->sd_mounted = s_sd_mounted;
    st->nand_mounted = s_nand_mounted;
    st->nand_read_only = s_nand_ro;

#ifndef EPASS_HOST_TEST
    uint64_t now_us = bsp_timer_get_us64();
    if (s_free_cache_valid && (now_us - s_free_cache_us) < 2000000ULL) {
        st->sd_total_kib   = s_sd_mounted   ? s_sd_total_kib_cached   : 0U;
        st->sd_free_kib    = s_sd_mounted   ? s_sd_free_kib_cached    : 0U;
        st->nand_total_kib = s_nand_mounted ? s_nand_total_kib_cached : 0U;
        st->nand_free_kib  = s_nand_mounted ? s_nand_free_kib_cached  : 0U;
        return;
    }
#endif

    if (s_sd_mounted && f_getfree("0:", &fre_clust, &fs) == FR_OK && fs) {
        uint64_t tot_sect = (uint64_t)(fs->n_fatent - 2U) * fs->csize;
        uint64_t fre_sect = (uint64_t)fre_clust * fs->csize;
        st->sd_total_kib = (uint32_t)(tot_sect / 2ULL);
        st->sd_free_kib = (uint32_t)(fre_sect / 2ULL);
    }
    if (s_nand_mounted && f_getfree("1:", &fre_clust, &fs) == FR_OK && fs) {
        uint64_t tot_sect = (uint64_t)(fs->n_fatent - 2U) * fs->csize;
        uint64_t fre_sect = (uint64_t)fre_clust * fs->csize;
        st->nand_total_kib = (uint32_t)((tot_sect * 2048ULL) / 1024ULL);
        st->nand_free_kib = (uint32_t)((fre_sect * 2048ULL) / 1024ULL);
    }

#ifndef EPASS_HOST_TEST
    s_sd_total_kib_cached   = st->sd_total_kib;
    s_sd_free_kib_cached    = st->sd_free_kib;
    s_nand_total_kib_cached = st->nand_total_kib;
    s_nand_free_kib_cached  = st->nand_free_kib;
    s_free_cache_us         = now_us;
    s_free_cache_valid      = true;
#endif
}

static bool has_prefix(const char *s, const char *pfx, const char **rest)
{
    size_t len = strlen(pfx);
    if (strncmp(s, pfx, len) == 0) {
        *rest = s + len;
        return true;
    }
    return false;
}

bool vfs_resolve_path(const char *logical_path, char *out_fatfs_path, size_t out_sz)
{
    const char *rest = NULL;
    const char *rel = NULL;

    if (!logical_path || !out_fatfs_path || out_sz < 4U) {
        return false;
    }
    if ((logical_path[0] == '0' || logical_path[0] == '1') && logical_path[1] == ':') {
        snprintf(out_fatfs_path, out_sz, "%s", logical_path);
        return true;
    }

    bool force_sd = false;
    if (has_prefix(logical_path, "/mnt/epass-data/", &rest)) {
        rel = rest;
    } else if (strcmp(logical_path, "/mnt/epass-data") == 0) {
        rel = "";
    } else if (has_prefix(logical_path, "/sd/", &rest)) {
        rel = rest;
        force_sd = true;
    } else if (strcmp(logical_path, "/sd") == 0) {
        rel = "";
        force_sd = true;
    } else if (has_prefix(logical_path, "/root/", &rest) &&
               !has_prefix(logical_path, "/root/res/", &rest) &&
               strcmp(logical_path, "/root/res") != 0 &&
               !has_prefix(logical_path, "/root/apps/", &rest) &&
               strcmp(logical_path, "/root/apps") != 0) {
        rel = logical_path + 6; /* /root/<subpath> -> <subpath> on data volume */
    } else if (strcmp(logical_path, "/root") == 0) {
        rel = "";
    } else if (has_prefix(logical_path, "/assets/", &rest) || strcmp(logical_path, "/assets") == 0) {
        rel = logical_path + 1; /* assets/... */
    } else if (has_prefix(logical_path, "/dispimg/", &rest) || strcmp(logical_path, "/dispimg") == 0) {
        rel = logical_path + 1;
    } else if (has_prefix(logical_path, "/app/", &rest) || strcmp(logical_path, "/app") == 0) {
        rel = logical_path + 1;
    } else if (has_prefix(logical_path, "/root/themes/", &rest) || strcmp(logical_path, "/root/themes") == 0) {
        rel = logical_path + 6; /* themes/... */
    } else {
        rel = (logical_path[0] == '/') ? (logical_path + 1) : logical_path;
    }

    /* Strip trailing slashes on non-root relative paths so FatFs f_opendir/f_stat accept them */
    char rel_buf[240];
    snprintf(rel_buf, sizeof(rel_buf), "%s", rel);
    size_t rlen = strlen(rel_buf);
    while (rlen > 0U && rel_buf[rlen - 1U] == '/') {
        rel_buf[--rlen] = '\0';
    }
    rel = rel_buf;

    const char *drv = force_sd ? "0:" :
                      (s_sd_mounted ? "0:" : (s_nand_mounted ? "1:" : "0:"));
    if (!force_sd && s_sd_mounted && s_nand_mounted && rel[0] != '\0') {
        char cand[256];
        FILINFO fno;
        snprintf(cand, sizeof(cand), "0:/%s", rel);
        if (f_stat(cand, &fno) == FR_OK) {
            snprintf(out_fatfs_path, out_sz, "%s", cand);
            return true;
        }
        snprintf(cand, sizeof(cand), "1:/%s", rel);
        if (f_stat(cand, &fno) == FR_OK) {
            snprintf(out_fatfs_path, out_sz, "%s", cand);
            return true;
        }
    }

    if (rel[0] == '\0') {
        snprintf(out_fatfs_path, out_sz, "%s/", drv);
    } else {
        snprintf(out_fatfs_path, out_sz, "%s/%s", drv, rel);
    }
    return true;
}

syscfg_data_t *vfs_get_syscfg(void)
{
    return &s_syscfg;
}

int vfs_save_syscfg(void)
{
    const char *cfg_drv = active_cfg_drive();
    if (!cfg_drv) {
        return -1;
    }
    syscfg_backend_t be = {
        .read_slot = fatfs_syscfg_read,
        .write_slot = fatfs_syscfg_write,
        .ctx = (void *)cfg_drv,
    };
    return syscfg_save(&be, &s_syscfg);
}

int vfs_storage_sync_nand(void)
{
    if (!s_nand_mounted || s_nand_ro) {
        return 0;
    }
    return (disk_ioctl(DISK_PDRV_NAND, CTRL_SYNC, NULL) == RES_OK) ? 0 : -1;
}

__attribute__((weak)) void epass_safe_reboot_quiesce(void)
{
}

void epass_safe_reboot(void)
{
    epass_safe_reboot_quiesce();
    (void)vfs_storage_sync_nand();
#ifndef EPASS_HOST_TEST
    if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    bsp_wdt_reboot_now();
#endif
}

nand_dhara_dev_t *vfs_get_nand_dhara(void)
{
    return &s_nand_dhara;
}
