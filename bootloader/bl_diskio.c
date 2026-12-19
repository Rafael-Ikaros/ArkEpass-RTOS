#include "bl_diskio.h"
#include "bsp_mmc.h"
#include "ff.h"
#include "diskio.h"
#include <string.h>

static nand_dhara_dev_t *s_nand_dev = NULL;

void bl_diskio_bind_nand(nand_dhara_dev_t *dev)
{
    s_nand_dev = dev;
}

uint8_t *bl_diskio_ramdisk_ptr(void)
{
    return (uint8_t *)(uintptr_t)BL_RAMDISK_BASE_ADDR;
}

void bl_diskio_ramdisk_clear(void)
{
    memset(bl_diskio_ramdisk_ptr(), 0, (size_t)BL_RAMDISK_SECTOR_COUNT * BL_RAMDISK_SECTOR_SIZE);
}

DSTATUS disk_status(BYTE pdrv)
{
    if (pdrv == 0) {
        return bsp_mmc_is_present() ? 0 : STA_NOINIT;
    }
    if (pdrv == 1) {
        return (s_nand_dev && s_nand_dev->initialized) ? 0 : STA_NOINIT;
    }
    if (pdrv == 2) {
        return 0;
    }
    return STA_NOINIT;
}

DSTATUS disk_initialize(BYTE pdrv)
{
    return disk_status(pdrv);
}

DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count)
{
    if (!buff || count == 0U) return RES_PARERR;

    if (pdrv == 0) {
        return (bsp_mmc_read_blocks((uint32_t)sector, (uint32_t)count, buff) == 0) ? RES_OK : RES_ERROR;
    }
    if (pdrv == 1) {
        if (!s_nand_dev || !s_nand_dev->initialized) return RES_NOTRDY;
        dhara_error_t err = DHARA_E_NONE;
        uint32_t ssz = s_nand_dev->ops.page_size;
        for (UINT i = 0; i < count; i++) {
            if (nand_dhara_read_sector(s_nand_dev, (uint32_t)sector + i, buff + (size_t)i * ssz, &err) != 0) {
                return RES_ERROR;
            }
        }
        return RES_OK;
    }
    if (pdrv == 2) {
        if ((uint32_t)sector + (uint32_t)count > BL_RAMDISK_SECTOR_COUNT) return RES_PARERR;
        memcpy(buff, bl_diskio_ramdisk_ptr() + (size_t)sector * BL_RAMDISK_SECTOR_SIZE,
               (size_t)count * BL_RAMDISK_SECTOR_SIZE);
        return RES_OK;
    }
    return RES_PARERR;
}

DRESULT disk_write(BYTE pdrv, const BYTE *buff, LBA_t sector, UINT count)
{
    if (!buff || count == 0U) return RES_PARERR;

    if (pdrv == 0) {
        return (bsp_mmc_write_blocks((uint32_t)sector, (uint32_t)count, buff) == 0) ? RES_OK : RES_ERROR;
    }
    if (pdrv == 1) {
        if (!s_nand_dev || !s_nand_dev->initialized) return RES_NOTRDY;
        if (s_nand_dev->ops.read_only) return RES_WRPRT;
        dhara_error_t err = DHARA_E_NONE;
        uint32_t ssz = s_nand_dev->ops.page_size;
        for (UINT i = 0; i < count; i++) {
            if (nand_dhara_write_sector(s_nand_dev, (uint32_t)sector + i, buff + (size_t)i * ssz, &err) != 0) {
                return RES_ERROR;
            }
        }
        return RES_OK;
    }
    if (pdrv == 2) {
        if ((uint32_t)sector + (uint32_t)count > BL_RAMDISK_SECTOR_COUNT) return RES_PARERR;
        memcpy(bl_diskio_ramdisk_ptr() + (size_t)sector * BL_RAMDISK_SECTOR_SIZE, buff,
               (size_t)count * BL_RAMDISK_SECTOR_SIZE);
        return RES_OK;
    }
    return RES_PARERR;
}

DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff)
{
    if (pdrv == 0) {
        const mmc_card_info_t *ci = bsp_mmc_get_info();
        if (!ci || !ci->present) return RES_NOTRDY;
        switch (cmd) {
        case CTRL_SYNC:        return RES_OK;
        case GET_SECTOR_COUNT: *(LBA_t *)buff = ci->sector_count; return RES_OK;
        case GET_SECTOR_SIZE:  *(WORD *)buff = 512U; return RES_OK;
        case GET_BLOCK_SIZE:   *(DWORD *)buff = 1U; return RES_OK;
        default:               return RES_PARERR;
        }
    }
    if (pdrv == 1) {
        if (!s_nand_dev || !s_nand_dev->initialized) return RES_NOTRDY;
        switch (cmd) {
        case CTRL_SYNC: {
            dhara_error_t err = DHARA_E_NONE;
            return (nand_dhara_sync(s_nand_dev, &err) == 0) ? RES_OK : RES_ERROR;
        }
        case GET_SECTOR_COUNT: *(LBA_t *)buff = nand_dhara_capacity_sectors(s_nand_dev); return RES_OK;
        case GET_SECTOR_SIZE:  *(WORD *)buff = (WORD)s_nand_dev->ops.page_size; return RES_OK;
        case GET_BLOCK_SIZE:   *(DWORD *)buff = 4U; return RES_OK;
        default:               return RES_PARERR;
        }
    }
    if (pdrv == 2) {
        switch (cmd) {
        case CTRL_SYNC:        return RES_OK;
        case GET_SECTOR_COUNT: *(LBA_t *)buff = BL_RAMDISK_SECTOR_COUNT; return RES_OK;
        case GET_SECTOR_SIZE:  *(WORD *)buff = BL_RAMDISK_SECTOR_SIZE; return RES_OK;
        case GET_BLOCK_SIZE:   *(DWORD *)buff = 1U; return RES_OK;
        default:               return RES_PARERR;
        }
    }
    return RES_PARERR;
}
