#include <stdlib.h>
#include <string.h>
#include "ff.h"
#include "diskio.h"
#include "diskio_rtos.h"

#ifndef EPASS_HOST_TEST
#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"
#endif

static diskio_sd_ops_t s_sd_ops;
static nand_dhara_dev_t *s_nand_dev = NULL;
static diskio_nand_stats_t s_nand_stats;
#ifndef EPASS_HOST_TEST
static SemaphoreHandle_t s_nand_dhara_mtx = NULL;

static void nand_dhara_lock(void)
{
    if (xTaskGetSchedulerState() != taskSCHEDULER_RUNNING) {
        return;
    }
    if (s_nand_dhara_mtx == NULL) {
        taskENTER_CRITICAL();
        if (s_nand_dhara_mtx == NULL) {
            s_nand_dhara_mtx = xSemaphoreCreateMutex();
        }
        taskEXIT_CRITICAL();
    }
    if (s_nand_dhara_mtx != NULL) {
        (void)xSemaphoreTake(s_nand_dhara_mtx, portMAX_DELAY);
    }
}

static void nand_dhara_unlock(void)
{
    if (s_nand_dhara_mtx != NULL && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
        (void)xSemaphoreGive(s_nand_dhara_mtx);
    }
}
#else
static inline void nand_dhara_lock(void) {}
static inline void nand_dhara_unlock(void) {}
#endif

void diskio_rtos_bind_sd(const diskio_sd_ops_t *sd_ops)
{
    if (sd_ops) {
        s_sd_ops = *sd_ops;
    } else {
        memset(&s_sd_ops, 0, sizeof(s_sd_ops));
    }
}

void diskio_rtos_bind_nand(nand_dhara_dev_t *nand_dev)
{
    s_nand_dev = nand_dev;
}

void diskio_rtos_get_nand_stats(diskio_nand_stats_t *out)
{
    if (!out) {
        return;
    }
    nand_dhara_lock();
    *out = s_nand_stats;
    nand_dhara_unlock();
}

void diskio_rtos_reset_nand_stats(void)
{
    nand_dhara_lock();
    memset(&s_nand_stats, 0, sizeof(s_nand_stats));
    nand_dhara_unlock();
}

DSTATUS disk_status(BYTE pdrv)
{
    if (pdrv == DISK_PDRV_SD) {
        if (!s_sd_ops.is_present || !s_sd_ops.is_present()) {
            return STA_NOINIT | STA_NODISK;
        }
        return 0;
    }
    if (pdrv == DISK_PDRV_NAND) {
        if (!s_nand_dev || !s_nand_dev->initialized) {
            return STA_NOINIT;
        }
        return s_nand_dev->ops.read_only ? STA_PROTECT : 0;
    }
    return STA_NOINIT;
}

DSTATUS disk_initialize(BYTE pdrv)
{
    return disk_status(pdrv);
}

DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count)
{
    if (pdrv == DISK_PDRV_SD) {
        if (!s_sd_ops.read_blocks || !s_sd_ops.is_present || !s_sd_ops.is_present()) {
            return RES_NOTRDY;
        }
        return (s_sd_ops.read_blocks((uint32_t)sector, (uint32_t)count, buff) == 0) ? RES_OK : RES_ERROR;
    }
    if (pdrv == DISK_PDRV_NAND) {
        if (!s_nand_dev || !s_nand_dev->initialized) {
            return RES_NOTRDY;
        }
        nand_dhara_lock();
        uint32_t psize = s_nand_dev->ops.page_size;
        DRESULT res = RES_OK;
        for (UINT i = 0; i < count; i++) {
            dhara_error_t err = DHARA_E_NONE;
            if (nand_dhara_read_sector(s_nand_dev, (uint32_t)sector + i, buff + i * psize, &err) != 0) {
                s_nand_stats.read_err++;
                s_nand_stats.last_dhara_err = (int32_t)err;
                s_nand_stats.last_op = 1U;
                s_nand_stats.last_sector = (uint32_t)sector + i;
                res = RES_ERROR;
                break;
            }
        }
        nand_dhara_unlock();
        return res;
    }
    return RES_PARERR;
}

DRESULT disk_write(BYTE pdrv, const BYTE *buff, LBA_t sector, UINT count)
{
    if (pdrv == DISK_PDRV_SD) {
        if (!s_sd_ops.write_blocks || !s_sd_ops.is_present || !s_sd_ops.is_present()) {
            return RES_NOTRDY;
        }
        return (s_sd_ops.write_blocks((uint32_t)sector, (uint32_t)count, buff) == 0) ? RES_OK : RES_ERROR;
    }
    if (pdrv == DISK_PDRV_NAND) {
        if (!s_nand_dev || !s_nand_dev->initialized) {
            return RES_NOTRDY;
        }
        if (s_nand_dev->ops.read_only) {
            return RES_WRPRT;
        }
        nand_dhara_lock();
        uint32_t psize = s_nand_dev->ops.page_size;
        DRESULT res = RES_OK;
        for (UINT i = 0; i < count; i++) {
            dhara_error_t err = DHARA_E_NONE;
            if (nand_dhara_write_sector(s_nand_dev, (uint32_t)sector + i, buff + i * psize, &err) != 0) {
                s_nand_stats.write_err++;
                s_nand_stats.last_dhara_err = (int32_t)err;
                s_nand_stats.last_op = 2U;
                s_nand_stats.last_sector = (uint32_t)sector + i;
                res = RES_ERROR;
                break;
            }
        }
        nand_dhara_unlock();
        return res;
    }
    return RES_PARERR;
}

DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff)
{
    if (pdrv == DISK_PDRV_SD) {
        if (!s_sd_ops.is_present || !s_sd_ops.is_present()) {
            return RES_NOTRDY;
        }
        switch (cmd) {
        case CTRL_SYNC:
            return RES_OK;
        case GET_SECTOR_COUNT:
            *(LBA_t *)buff = (LBA_t)(s_sd_ops.sector_count ? s_sd_ops.sector_count() : 0U);
            return RES_OK;
        case GET_SECTOR_SIZE:
            *(WORD *)buff = 512U;
            return RES_OK;
        case GET_BLOCK_SIZE:
            *(DWORD *)buff = 128U; /* 64 KiB erase block hint */
            return RES_OK;
        case CTRL_TRIM:
            return RES_OK;
        default:
            return RES_PARERR;
        }
    }
    if (pdrv == DISK_PDRV_NAND) {
        if (!s_nand_dev || !s_nand_dev->initialized) {
            return RES_NOTRDY;
        }
        switch (cmd) {
        case CTRL_SYNC: {
            dhara_error_t err = DHARA_E_NONE;
            nand_dhara_lock();
            int rc = nand_dhara_sync(s_nand_dev, &err);
            if (rc != 0) {
                s_nand_stats.sync_err++;
                s_nand_stats.last_dhara_err = (int32_t)err;
                s_nand_stats.last_op = 3U;
                s_nand_stats.last_sector = 0U;
            }
            nand_dhara_unlock();
            return (rc == 0) ? RES_OK : RES_ERROR;
        }
        case GET_SECTOR_COUNT:
            *(LBA_t *)buff = (LBA_t)nand_dhara_capacity_sectors(s_nand_dev);
            return RES_OK;
        case GET_SECTOR_SIZE:
            *(WORD *)buff = (WORD)s_nand_dev->ops.page_size;
            return RES_OK;
        case GET_BLOCK_SIZE:
            *(DWORD *)buff = (DWORD)s_nand_dev->ops.pages_per_block;
            return RES_OK;
        case CTRL_TRIM: {
            LBA_t *range = (LBA_t *)buff;
            if (s_nand_dev->ops.read_only) {
                return RES_WRPRT;
            }
            /* Bound synchronous TRIM to avoid blocking NAND mutex for seconds on huge files */
            if (!range || range[1] < range[0] || (range[1] - range[0]) >= 32U) {
                return RES_OK;
            }
            nand_dhara_lock();
            DRESULT res = RES_OK;
            for (LBA_t s = range[0]; s <= range[1]; s++) {
                dhara_error_t err = DHARA_E_NONE;
                if (nand_dhara_trim_sector(s_nand_dev, (uint32_t)s, &err) != 0) {
                    s_nand_stats.trim_err++;
                    s_nand_stats.last_dhara_err = (int32_t)err;
                    s_nand_stats.last_op = 4U;
                    s_nand_stats.last_sector = (uint32_t)s;
                    res = RES_ERROR;
                    break;
                }
            }
            nand_dhara_unlock();
            return res;
        }
        default:
            return RES_PARERR;
        }
    }
    return RES_PARERR;
}

void *ff_memalloc(UINT msize)
{
    return malloc(msize);
}

void ff_memfree(void *mblock)
{
    free(mblock);
}

#if FF_FS_REENTRANT
static SemaphoreHandle_t s_ff_mutex[FF_VOLUMES + 1];

int ff_mutex_create(int vol)
{
    if (vol < 0 || vol > FF_VOLUMES) {
        return 0;
    }
    if (s_ff_mutex[vol] == NULL) {
        s_ff_mutex[vol] = xSemaphoreCreateMutex();
    }
    return (s_ff_mutex[vol] != NULL) ? 1 : 0;
}

void ff_mutex_delete(int vol)
{
    if (vol >= 0 && vol <= FF_VOLUMES && s_ff_mutex[vol] != NULL) {
        vSemaphoreDelete(s_ff_mutex[vol]);
        s_ff_mutex[vol] = NULL;
    }
}

int ff_mutex_take(int vol)
{
    if (vol < 0 || vol > FF_VOLUMES || s_ff_mutex[vol] == NULL) {
        return 0;
    }
    if (xTaskGetSchedulerState() != taskSCHEDULER_RUNNING) {
        return 1;
    }
    return (xSemaphoreTake(s_ff_mutex[vol], pdMS_TO_TICKS(FF_FS_TIMEOUT)) == pdTRUE) ? 1 : 0;
}

void ff_mutex_give(int vol)
{
    if (vol < 0 || vol > FF_VOLUMES || s_ff_mutex[vol] == NULL) {
        return;
    }
    if (xTaskGetSchedulerState() != taskSCHEDULER_RUNNING) {
        return;
    }
    xSemaphoreGive(s_ff_mutex[vol]);
}
#endif
