#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vfs_storage.h"
#include "diskio_rtos.h"
#include "epass_fw_header.h"

#ifndef EPASS_HOST_TEST
#include "FreeRTOS.h"
#include "task.h"
#include "boot_splash.h"
#include "bsp_disp.h"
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
static bool s_nand_format_blocked = false;
static syscfg_data_t s_syscfg;

static bool     s_free_cache_valid = false;
#ifndef EPASS_HOST_TEST
static uint64_t s_free_cache_us = 0ULL;
static uint32_t s_sd_total_kib_cached = 0U;
static uint32_t s_sd_free_kib_cached = 0U;
static uint32_t s_nand_total_kib_cached = 0U;
static uint32_t s_nand_free_kib_cached = 0U;
#endif

bool vfs_storage_is_sd_mounted(void)        { return s_sd_mounted; }
bool vfs_storage_is_nand_mounted(void)      { return s_nand_mounted; }
bool vfs_storage_is_nand_read_only(void)    { return s_nand_ro; }
bool vfs_storage_is_nand_format_blocked(void) { return s_nand_format_blocked; }

const char *vfs_storage_active_data_drive(void)
{
    if (s_nand_mounted && !s_nand_ro) {
        return "1:";
    }
    if (s_sd_mounted) {
        return "0:";
    }
    return "1:";
}

bool vfs_nand_should_auto_mkfs(bool dhara_resumed, bool data_blank)
{
    /* Only auto-format truly virgin/erased NAND. Any existing DHARA metadata or
     * non-0xFF user/UBIFS payload blocks automatic formatting to prevent data loss. */
    return !dhara_resumed && data_blank;
}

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

    memset(buf, 0, len);
    snprintf(path, sizeof(path), "%s/epass_cfg_%c.bin", drive, slot == 0 ? 'a' : 'b');
    if (f_open(&fil, path, FA_READ) != FR_OK) {
        return -1;
    }
    FRESULT fr = f_read(&fil, buf, (UINT)len, &br);
    f_close(&fil);
    return (fr == FR_OK &&
            (br == len || br == SYSCFG_V1_WIFI_SIZE || br == SYSCFG_V1_BASE_SIZE)) ? 0 : -1;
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

static uint32_t rd_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static void wr_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

/* Format ONLY Partition 1 (start_lba .. start_lba + part_sectors - 1) as strict FAT32,
 * preserving LBA 0..start_lba-1 (MBR, eGON SPL, RTOS EPFW, and Stage-1.5 Bootloader). */
static int sd_format_fat32_partition(uint32_t start_lba, uint32_t part_sectors, uint32_t serial_num)
{
    const uint16_t reserved = 32U;
    const uint8_t num_fats = 2U;
    uint8_t spc;

    if (part_sectors < 532480U) {           /* < 260 MiB */
        spc = 1U;
    } else if (part_sectors < 16777216U) {  /* < 8 GiB */
        spc = 8U;
    } else if (part_sectors < 33554432U) {  /* < 16 GiB */
        spc = 16U;
    } else if (part_sectors < 67108864U) {  /* < 32 GiB */
        spc = 32U;
    } else {                                /* >= 32 GiB (64/128/256 GB SDXC) */
        spc = 64U;
    }

    uint32_t fat_secs = 0U, sysect = 0U, clusters = 0U;
    for (int it = 0; it < 4; it++) {
        sysect = (uint32_t)reserved + (uint32_t)num_fats * fat_secs;
        if (part_sectors <= sysect) {
            return -1;
        }
        clusters = (part_sectors - sysect) / (uint32_t)spc;
        fat_secs = (uint32_t)((((uint64_t)clusters + 2ULL) * 4ULL + 511ULL) / 512ULL);
    }
    sysect = (uint32_t)reserved + (uint32_t)num_fats * fat_secs;
    clusters = (part_sectors - sysect) / (uint32_t)spc;
    if (clusters < 65525U) {
        return -2;
    }

    /* Fast zero-fill of FAT1 + FAT2 + Root Cluster 2 in 64-sector (32 KiB) chunks */
    uint32_t zero_chunk_secs = 64U;
    uint8_t *zbuf = (uint8_t *)calloc(zero_chunk_secs, 512U);
    if (!zbuf) {
        zero_chunk_secs = 8U;
        zbuf = (uint8_t *)calloc(zero_chunk_secs, 512U);
        if (!zbuf) {
            return -3;
        }
    }

    uint32_t cur = start_lba + (uint32_t)reserved;
    uint32_t total_zero = (uint32_t)num_fats * fat_secs + (uint32_t)spc;
    uint32_t rem = total_zero;
    while (rem > 0U) {
        uint32_t n = (rem > zero_chunk_secs) ? zero_chunk_secs : rem;
        if (disk_write(DISK_PDRV_SD, zbuf, (LBA_t)cur, (UINT)n) != RES_OK) {
            free(zbuf);
            return -4;
        }
        cur += n;
        rem -= n;
    }
    free(zbuf);

    uint8_t sec[512];
    /* VBR (sector 0 & backup sector 6) */
    memset(sec, 0, sizeof(sec));
    sec[0] = 0xEB; sec[1] = 0x58; sec[2] = 0x90;
    memcpy(sec + 3, "MSDOS5.0", 8);
    wr_le16(sec + 11, 512U);
    sec[13] = spc;
    wr_le16(sec + 14, reserved);
    sec[16] = num_fats;
    wr_le16(sec + 17, 0U);
    wr_le16(sec + 19, 0U);
    sec[21] = 0xF8;
    wr_le16(sec + 22, 0U);
    wr_le16(sec + 24, 63U);
    wr_le16(sec + 26, 255U);
    wr_le32(sec + 28, start_lba);
    wr_le32(sec + 32, part_sectors);
    wr_le32(sec + 36, fat_secs);
    wr_le16(sec + 40, 0U);
    wr_le16(sec + 42, 0U);
    wr_le32(sec + 44, 2U); /* Root cluster = 2 */
    wr_le16(sec + 48, 1U); /* FSInfo sector = 1 */
    wr_le16(sec + 50, 6U); /* Backup VBR sector = 6 */
    sec[64] = 0x80;
    sec[66] = 0x29;
    wr_le32(sec + 67, serial_num);
    memcpy(sec + 71, "EPASS-SD   ", 11);
    memcpy(sec + 82, "FAT32   ", 8);
    sec[510] = 0x55; sec[511] = 0xAA;
    if (disk_write(DISK_PDRV_SD, sec, (LBA_t)start_lba, 1U) != RES_OK ||
        disk_write(DISK_PDRV_SD, sec, (LBA_t)(start_lba + 6U), 1U) != RES_OK) {
        return -5;
    }

    /* FSInfo (sector 1 & backup sector 7) */
    memset(sec, 0, sizeof(sec));
    wr_le32(sec + 0, 0x41615252UL);
    wr_le32(sec + 484, 0x61417272UL);
    wr_le32(sec + 488, clusters - 1U);
    wr_le32(sec + 492, 3U);
    sec[510] = 0x55; sec[511] = 0xAA;
    if (disk_write(DISK_PDRV_SD, sec, (LBA_t)(start_lba + 1U), 1U) != RES_OK ||
        disk_write(DISK_PDRV_SD, sec, (LBA_t)(start_lba + 7U), 1U) != RES_OK) {
        return -6;
    }

    /* FAT1 & FAT2 head sector (clusters 0, 1, and cluster 2 EOF) */
    memset(sec, 0, sizeof(sec));
    wr_le32(sec + 0, 0x0FFFFFF8UL);
    wr_le32(sec + 4, 0x0FFFFFFFUL);
    wr_le32(sec + 8, 0x0FFFFFFFUL);
    if (disk_write(DISK_PDRV_SD, sec, (LBA_t)(start_lba + reserved), 1U) != RES_OK ||
        disk_write(DISK_PDRV_SD, sec, (LBA_t)(start_lba + reserved + fat_secs), 1U) != RES_OK) {
        return -7;
    }

    /* Root directory cluster 2: volume label entry "EPASS-SD   " */
    memset(sec, 0, sizeof(sec));
    memcpy(sec + 0, "EPASS-SD   ", 11);
    sec[11] = 0x08;
    if (disk_write(DISK_PDRV_SD, sec, (LBA_t)(start_lba + sysect), 1U) != RES_OK) {
        return -8;
    }

    (void)disk_ioctl(DISK_PDRV_SD, CTRL_SYNC, NULL);
    return 0;
}

/* Auto-expand freshly flashed epass-sdcard.img Partition 1 (40 MiB, serial=0x20261220)
 * to fill the full physical TF card capacity without touching LBA 0..24575 boot images. */
int vfs_storage_auto_expand_sd(void)
{
    uint8_t mbr[512];
    uint8_t vbr[512];
    LBA_t card_sectors_lba = 0;

    if (disk_ioctl(DISK_PDRV_SD, GET_SECTOR_COUNT, &card_sectors_lba) != RES_OK) {
        return 0;
    }
    uint32_t card_sectors = (uint32_t)card_sectors_lba;
    if (card_sectors <= EPASS_SD_FAT_START_SECTOR + 73728U) {
        return 0;
    }
    if (disk_read(DISK_PDRV_SD, mbr, 0, 1U) != RES_OK) {
        return 0;
    }
    if (mbr[510] != 0x55 || mbr[511] != 0xAA) {
        return 0;
    }

    /* Strict check: Partition 1 starts at 24576 (0x0C FAT32 LBA), Partitions 2..4 unused */
    uint8_t p1_type = mbr[446 + 4];
    uint32_t p1_start = rd_le32(mbr + 446 + 8);
    uint32_t p1_secs  = rd_le32(mbr + 446 + 12);
    if (p1_type != 0x0C || p1_start != EPASS_SD_FAT_START_SECTOR) {
        return 0;
    }
    if (mbr[446 + 16 + 4] != 0 || mbr[446 + 32 + 4] != 0 || mbr[446 + 48 + 4] != 0) {
        return 0;
    }

    uint32_t target_secs = card_sectors - EPASS_SD_FAT_START_SECTOR;
    if (target_secs <= p1_secs + 32768U) { /* Already expanded (within 16 MiB) */
        return 0;
    }

    /* Only auto-expand untouched factory image (serial=0x20261220, with label="EPASS-SD   "
     * or compact <= 64 MiB factory partition if OS modified the volume label). */
    if (disk_read(DISK_PDRV_SD, vbr, (LBA_t)EPASS_SD_FAT_START_SECTOR, 1U) != RES_OK) {
        return 0;
    }
    uint32_t vbr_serial = rd_le32(vbr + 67);
    bool label_match = (memcmp(vbr + 71, "EPASS-SD   ", 11) == 0);
    if (vbr[510] != 0x55 || vbr[511] != 0xAA ||
        vbr_serial != 0x20261220UL ||
        (!label_match && p1_secs > 131072U)) {
        return 0;
    }

    printf("[vfs] Auto-expanding TF card FAT32: %lu MiB -> %lu MiB...\n",
           (unsigned long)(p1_secs / 2048U), (unsigned long)(target_secs / 2048U));

#ifndef EPASS_HOST_TEST
    bsp_wdt_suspend();
#endif
    int rc = 1;
    wr_le32(mbr + 446 + 12, target_secs);
    if (disk_write(DISK_PDRV_SD, mbr, 0, 1U) != RES_OK) {
        printf("[vfs] MBR update failed during SD auto-expand\n");
        rc = -1;
    } else {
        int frc = sd_format_fat32_partition(EPASS_SD_FAT_START_SECTOR, target_secs, 0x2026E001UL);
        if (frc != 0) {
            printf("[vfs] SD auto-expand FAT32 format failed (rc=%d)\n", frc);
            rc = frc;
        } else {
            printf("[vfs] TF card auto-expanded cleanly to %lu MiB!\n", (unsigned long)(target_secs / 2048U));
        }
    }
#ifndef EPASS_HOST_TEST
    bsp_wdt_resume();
#endif
    return rc;
}

/* Safe TF card formatter: preserves hybrid cold-boot MBR + SPL/RTOS/Bootloader (< 12 MiB)
 * if present, expanding Partition 1 to full TF card capacity; otherwise runs standard f_mkfs. */
static int vfs_storage_format_sd_safe_inner(void)
{
    uint8_t mbr[512];
    LBA_t card_sectors_lba = 0;

    (void)f_mount(NULL, "0:", 0);
    s_sd_mounted = false;

    if (disk_ioctl(DISK_PDRV_SD, GET_SECTOR_COUNT, &card_sectors_lba) == RES_OK &&
        disk_read(DISK_PDRV_SD, mbr, 0, 1U) == RES_OK &&
        mbr[510] == 0x55 && mbr[511] == 0xAA &&
        mbr[446 + 4] == 0x0C &&
        rd_le32(mbr + 446 + 8) == EPASS_SD_FAT_START_SECTOR) {
        uint32_t card_sectors = (uint32_t)card_sectors_lba;
        if (card_sectors > EPASS_SD_FAT_START_SECTOR + 73728U) {
            uint32_t target_secs = card_sectors - EPASS_SD_FAT_START_SECTOR;
            wr_le32(mbr + 446 + 12, target_secs);
            if (disk_write(DISK_PDRV_SD, mbr, 0, 1U) != RES_OK) {
                return -1;
            }
            int rc = sd_format_fat32_partition(EPASS_SD_FAT_START_SECTOR, target_secs, 0x2026E002UL);
            if (rc != 0) {
                return rc;
            }
            return vfs_storage_mount_sd();
        }
    }

    static uint8_t s_mkfs_work[4096];
    MKFS_PARM opt = { FM_ANY | FM_SFD, 0, 0, 0, 0 };
    FRESULT fr = f_mkfs("0:", &opt, s_mkfs_work, sizeof(s_mkfs_work));
    if (fr != FR_OK) {
        return -(int)fr;
    }
    return vfs_storage_mount_sd();
}

int vfs_storage_format_sd_safe(void)
{
#ifndef EPASS_HOST_TEST
    bsp_wdt_suspend();
#endif
    int rc = vfs_storage_format_sd_safe_inner();
#ifndef EPASS_HOST_TEST
    bsp_wdt_resume();
#endif
    return rc;
}

int vfs_storage_mount_sd(void)
{
#ifndef EPASS_HOST_TEST
    /* ArkEPass B0.1 wires PF0-PF5 (mmc0) to the onboard XR819 SDIO Wi-Fi chip, not a TF slot. */
#ifdef EPASS_BIGSCREEN_LITE
    s_sd_mounted = false;
    return -1;
#else
    if (s_syscfg.board_rev == EPASS_BOARD_REV_B0_1) {
        s_sd_mounted = false;
        return -1;
    }
#endif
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
    (void)vfs_storage_auto_expand_sd();

    FRESULT fr = f_mount(&s_fs_sd, "0:", 1);
    if (fr == FR_OK) {
        s_sd_mounted = true;
        s_free_cache_valid = false;
        (void)f_mkdir("0:/assets");
        (void)f_mkdir("0:/apps");
        (void)f_mkdir("0:/dispimg");
        (void)f_mkdir("0:/log");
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

static bool nand_region_is_blank(const nand_raw_ops_t *ops)
{
    if (!ops || !ops->read || ops->page_size == 0U || ops->pages_per_block == 0U || ops->num_blocks == 0U) {
        return false;
    }
    uint8_t sample[256];
    uint32_t sample_len = (ops->page_size < sizeof(sample)) ? ops->page_size : (uint32_t)sizeof(sample);
    uint32_t checked = 0U;

    for (uint32_t rel = 0U; rel < ops->num_blocks && checked < 8U; rel++) {
        uint32_t blk = ops->start_block + rel;
        if (ops->is_bad && ops->is_bad(ops->ctx, blk)) {
            continue;
        }
        uint32_t page0 = blk * ops->pages_per_block;
        if (ops->read(ops->ctx, page0, 0U, sample_len, sample) != 0) {
            /* Fail-safe: unreadable NAND must never be treated as blank. */
            return false;
        }
        for (uint32_t i = 0U; i < sample_len; i++) {
            if (sample[i] != 0xFFU) {
                return false;
            }
        }
        checked++;
    }
    return checked > 0U;
}

static void vfs_nand_ensure_dirs(void)
{
    (void)f_mkdir("1:/assets");
    (void)f_mkdir("1:/apps");
    (void)f_mkdir("1:/dispimg");
    (void)f_mkdir("1:/log");
    (void)f_mkdir("1:/boot-animation");
    (void)f_mkdir("1:/themes");
    (void)f_mkdir("1:/update");
#ifndef EPASS_HOST_TEST
    boot_splash_ensure_readme("1:");
#endif
}

int vfs_storage_mount_nand(bool mkfs_if_empty)
{
    s_nand_format_blocked = false;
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
    FRESULT mount_fr = f_mount(&s_fs_nand, "1:", 1);
    if (mount_fr == FR_OK) {
        s_nand_mounted = true;
        s_nand_format_blocked = false;
        s_free_cache_valid = false;
        if (!s_nand_ro) {
            vfs_nand_ensure_dirs();
            dhara_error_t derr = DHARA_E_NONE;
            (void)nand_dhara_sync(&s_nand_dhara, &derr);
        }
        return 0;
    }
    if (mkfs_if_empty && !s_nand_ro) {
        bool data_blank = !s_nand_dhara.resumed &&
                          s_nand_dhara.initialized &&
                          nand_region_is_blank(&s_nand_dhara.ops);
        if (!vfs_nand_should_auto_mkfs(s_nand_dhara.resumed, data_blank)) {
            s_nand_mounted = false;
            s_nand_format_blocked = true;
            printf("[vfs] NAND mount failed (fr=%d, resumed=%d, blank=%d) -> REFUSING auto-format to protect user data! Run 'nand format YES' if intentional.\n",
                   (int)mount_fr, s_nand_dhara.resumed ? 1 : 0, data_blank ? 1 : 0);
            return -5;
        }
        static uint8_t s_mkfs_work[4096];
        printf("[vfs] Virgin SPI-NAND detected -> formatting DHARA volume as FAT...\n");
        MKFS_PARM opt = { FM_ANY | FM_SFD, 0, 0, 0, 0 };
        FRESULT fr = f_mkfs("1:", &opt, s_mkfs_work, sizeof(s_mkfs_work));
        if (fr == FR_OK && f_mount(&s_fs_nand, "1:", 1) == FR_OK) {
            (void)f_setlabel("1:EPASS-NAND");
            vfs_nand_ensure_dirs();
            dhara_error_t derr = DHARA_E_NONE;
            (void)nand_dhara_sync(&s_nand_dhara, &derr);
            s_nand_mounted = true;
            s_nand_format_blocked = false;
            s_free_cache_valid = false;
            printf("[vfs] SPI-NAND FAT formatted and mounted cleanly!\n");
            return 0;
        }
        printf("[vfs] SPI-NAND f_mkfs failed (fr=%d)\n", (int)fr);
    }
    s_nand_mounted = false;
    return -4;
}

static int vfs_storage_format_nand_force_inner(void)
{
    if (s_nand_ro) {
        printf("[vfs] Refusing forced NAND format while read-only\n");
        return -1;
    }
    (void)f_mount(NULL, "1:", 0);
    s_nand_mounted = false;
    s_free_cache_valid = false;

#ifndef EPASS_HOST_TEST
    const spinand_info_t *info = bsp_spinand_get_info();
    if (!info) {
        if (bsp_spinand_init(false) != 0) {
            return -2;
        }
        info = bsp_spinand_get_info();
    }
    if (!info || info->num_blocks <= EPASS_NAND_DATA_START_BLOCK) {
        return -2;
    }
    nand_raw_ops_t ops = {
        .page_size = info->page_size,
        .pages_per_block = info->pages_per_block,
        .start_block = EPASS_NAND_DATA_START_BLOCK,
        .num_blocks = info->num_blocks - EPASS_NAND_DATA_START_BLOCK,
        .read_only = false,
        .is_bad = spinand_is_bad_cb,
        .mark_bad = spinand_mark_bad_cb,
        .erase = spinand_erase_cb,
        .prog = spinand_prog_cb,
        .read = spinand_read_cb,
        .ctx = NULL,
    };
#else
    if (!s_nand_dhara.initialized || !s_nand_dhara.ops.erase) {
        return -2;
    }
    nand_raw_ops_t ops = s_nand_dhara.ops;
    ops.read_only = false;
#endif

    printf("[vfs] Explicit NAND format: erasing data blocks %u..%u...\n",
           (unsigned)ops.start_block, (unsigned)(ops.start_block + ops.num_blocks - 1U));
    for (uint32_t rel = 0U; rel < ops.num_blocks; rel++) {
        uint32_t blk = ops.start_block + rel;
        if (!ops.is_bad || !ops.is_bad(ops.ctx, blk)) {
            (void)ops.erase(ops.ctx, blk);
        }
    }
    nand_dhara_deinit(&s_nand_dhara);
    if (nand_dhara_init(&s_nand_dhara, &ops, 4U) != 0) {
        return -3;
    }
    diskio_rtos_bind_nand(&s_nand_dhara);

    static uint8_t s_mkfs_work[4096];
    MKFS_PARM opt = { FM_ANY | FM_SFD, 0, 0, 0, 0 };
    FRESULT fr = f_mkfs("1:", &opt, s_mkfs_work, sizeof(s_mkfs_work));
    if (fr != FR_OK || f_mount(&s_fs_nand, "1:", 1) != FR_OK) {
        printf("[vfs] Explicit NAND format failed (fr=%d)\n", (int)fr);
        return -4;
    }
    (void)f_setlabel("1:EPASS-NAND");
    vfs_nand_ensure_dirs();
    dhara_error_t derr = DHARA_E_NONE;
    (void)nand_dhara_sync(&s_nand_dhara, &derr);
    s_nand_mounted = true;
    s_nand_format_blocked = false;
    s_free_cache_valid = false;
    printf("[vfs] Explicit SPI-NAND format complete & mounted.\n");
    return 0;
}

int vfs_storage_format_nand_force(void)
{
#ifndef EPASS_HOST_TEST
    bsp_wdt_suspend();
#endif
    int rc = vfs_storage_format_nand_force_inner();
#ifndef EPASS_HOST_TEST
    bsp_wdt_resume();
#endif
    return rc;
}

int vfs_storage_init(bool nand_read_only)
{
    s_nand_ro = nand_read_only;
    syscfg_defaults(&s_syscfg);

#ifndef EPASS_HOST_TEST
    /* Mount SPI-NAND and load syscfg FIRST so B0.1 (where PF0-PF5/mmc0 is wired to
     * XR819 SDIO Wi-Fi rather than a TF slot) never triggers bsp_mmc_init() on mmc0. */
    if (!nand_read_only) {
        (void)vfs_storage_mount_nand(true);
    } else {
        (void)bsp_spinand_init(true);
    }

    if (s_nand_mounted) {
        syscfg_backend_t be = {
            .read_slot = fatfs_syscfg_read,
            .write_slot = fatfs_syscfg_write,
            .ctx = (void *)"1:",
        };
        (void)syscfg_load(&be, &s_syscfg);
    }

    bool is_b01 = (s_syscfg.board_rev == EPASS_BOARD_REV_B0_1);
#ifdef EPASS_BIGSCREEN_LITE
    is_b01 = true;
#else
    if (!is_b01 && !s_syscfg.hw_configured && bsp_disp_probe_ssd2828()) {
        is_b01 = true;
    }
#endif

    if (is_b01) {
        s_sd_mounted = false;
        if (!s_syscfg.hw_configured ||
            s_syscfg.board_rev != EPASS_BOARD_REV_B0_1 ||
            s_syscfg.screen_type != EPASS_SCREEN_LCD10_SSD2828) {
            printf("[vfs] Auto-configuring ArkEPass B0.1 (SSD2828 LCD10, EPM, skip HW wizard)\n");
            s_syscfg.board_rev = EPASS_BOARD_REV_B0_1;
            s_syscfg.screen_type = EPASS_SCREEN_LCD10_SSD2828;
            s_syscfg.swap_br = syscfg_default_swap_br(EPASS_SCREEN_LCD10_SSD2828);
            s_syscfg.usb_mode = 5U; /* USB_SVC_MODE_EPASS */
            s_syscfg.migration_flags |= SYSCFG_MIG_B01_DEFAULT_EPM;
            s_syscfg.hw_configured = 1U;
            s_syscfg.onboarding_done = 1U;
            (void)vfs_save_syscfg();
        } else if (syscfg_migrate_b01_default_epm(&s_syscfg)) {
            printf("[vfs] Migrated legacy B0.1 syscfg default USB mode -> %lu (EPM flag set)\n",
                   (unsigned long)s_syscfg.usb_mode);
            (void)vfs_save_syscfg();
        }
    } else {
        (void)vfs_storage_mount_sd();
        const char *cfg_drv = active_cfg_drive();
        if (cfg_drv != NULL && (!s_nand_mounted || cfg_drv[0] == '0')) {
            syscfg_backend_t be = {
                .read_slot = fatfs_syscfg_read,
                .write_slot = fatfs_syscfg_write,
                .ctx = (void *)cfg_drv,
            };
            (void)syscfg_load(&be, &s_syscfg);
        }
    }
#else
    (void)vfs_storage_mount_sd();
    const char *cfg_drv = active_cfg_drive();
    if (cfg_drv != NULL) {
        syscfg_backend_t be = {
            .read_slot = fatfs_syscfg_read,
            .write_slot = fatfs_syscfg_write,
            .ctx = (void *)cfg_drv,
        };
        (void)syscfg_load(&be, &s_syscfg);
    }
#endif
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

void vfs_format_kib(uint32_t kib, char *out, size_t out_sz)
{
    if (!out || out_sz == 0U) return;
    if (kib >= 1048576U) {
        uint32_t tenths = (uint32_t)(((uint64_t)kib * 10ULL + 524288ULL) / 1048576ULL);
        snprintf(out, out_sz, "%lu.%lu GB",
                 (unsigned long)(tenths / 10U), (unsigned long)(tenths % 10U));
    } else {
        snprintf(out, out_sz, "%lu MB", (unsigned long)(kib / 1024U));
    }
}

void vfs_format_kib_pair(uint32_t a_kib, uint32_t b_kib, char *out, size_t out_sz)
{
    if (!out || out_sz == 0U) return;
    if (b_kib >= 1048576U) {
        uint32_t at = (uint32_t)(((uint64_t)a_kib * 10ULL + 524288ULL) / 1048576ULL);
        uint32_t bt = (uint32_t)(((uint64_t)b_kib * 10ULL + 524288ULL) / 1048576ULL);
        snprintf(out, out_sz, "%lu.%lu/%lu.%lu GB",
                 (unsigned long)(at / 10U), (unsigned long)(at % 10U),
                 (unsigned long)(bt / 10U), (unsigned long)(bt % 10U));
    } else {
        snprintf(out, out_sz, "%lu/%lu MB",
                 (unsigned long)(a_kib / 1024U), (unsigned long)(b_kib / 1024U));
    }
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
    bool force_nand = false;
    if (has_prefix(logical_path, "/mnt/epass-data/", &rest)) {
        rel = rest;
        force_nand = true;
    } else if (strcmp(logical_path, "/mnt/epass-data") == 0) {
        rel = "";
        force_nand = true;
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

    /* Strict isolation: /mnt/epass-data ALWAYS targets SPI-NAND (1:), /sd ALWAYS targets TF/SD (0:).
     * Otherwise PRTS scanning both directories would read SD assets twice (as both Flash and SD). */
    const char *drv = force_sd   ? "0:" :
                      force_nand ? "1:" :
                      (s_sd_mounted ? "0:" : (s_nand_mounted ? "1:" : "0:"));
    if (!force_sd && !force_nand && s_sd_mounted && s_nand_mounted && rel[0] != '\0') {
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
