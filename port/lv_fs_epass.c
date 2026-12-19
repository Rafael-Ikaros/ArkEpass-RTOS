#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lvgl.h"
#include "ff.h"
#include "lv_fs_epass.h"
#include "romfs_assets.h"
#include "vfs_storage.h"

typedef struct {
    bool is_rom;
    const romfs_entry_t *rom;
    size_t rom_pos;
    FIL fil;
} epass_fs_file_t;

typedef struct {
    bool   is_rom;
    char   rom_path[256];
    size_t rom_cursor;
    DIR    dir;
} epass_fs_dir_t;

static void *fs_open_cb(lv_fs_drv_t *drv, const char *path, lv_fs_mode_t mode)
{
    (void)drv;
    if (!path) {
        return NULL;
    }

    char fpath[256];
    if (vfs_resolve_path(path, fpath, sizeof(fpath))) {
        BYTE fmode = 0;
        if (mode == LV_FS_MODE_WR) {
            fmode = FA_WRITE | FA_CREATE_ALWAYS;
        } else if (mode == (LV_FS_MODE_WR | LV_FS_MODE_RD)) {
            fmode = FA_READ | FA_WRITE | FA_OPEN_ALWAYS;
        } else {
            fmode = FA_READ;
        }
        epass_fs_file_t *fp = (epass_fs_file_t *)calloc(1, sizeof(*fp));
        if (!fp) {
            return NULL;
        }
        if (f_open(&fp->fil, fpath, fmode) == FR_OK) {
            fp->is_rom = false;
            return fp;
        }
        free(fp);
    }

    if (mode == LV_FS_MODE_RD) {
        const romfs_entry_t *rom = romfs_assets_find(path);
        if (rom != NULL) {
            epass_fs_file_t *fp = (epass_fs_file_t *)calloc(1, sizeof(*fp));
            if (!fp) {
                return NULL;
            }
            fp->is_rom = true;
            fp->rom = rom;
            fp->rom_pos = 0;
            return fp;
        }
    }
    return NULL;
}

static lv_fs_res_t fs_close_cb(lv_fs_drv_t *drv, void *file_p)
{
    (void)drv;
    epass_fs_file_t *fp = (epass_fs_file_t *)file_p;
    if (!fp) {
        return LV_FS_RES_INV_PARAM;
    }
    if (!fp->is_rom) {
        f_close(&fp->fil);
    }
    free(fp);
    return LV_FS_RES_OK;
}

static lv_fs_res_t fs_read_cb(lv_fs_drv_t *drv, void *file_p, void *buf, uint32_t btr, uint32_t *br)
{
    (void)drv;
    epass_fs_file_t *fp = (epass_fs_file_t *)file_p;
    if (!fp || !buf || !br) {
        return LV_FS_RES_INV_PARAM;
    }
    if (fp->is_rom) {
        size_t rem = (fp->rom_pos < fp->rom->size) ? (fp->rom->size - fp->rom_pos) : 0U;
        size_t n = (btr < rem) ? (size_t)btr : rem;
        if (n > 0U) {
            memcpy(buf, fp->rom->data + fp->rom_pos, n);
            fp->rom_pos += n;
        }
        *br = (uint32_t)n;
        return LV_FS_RES_OK;
    }
    UINT fbr = 0;
    FRESULT fr = f_read(&fp->fil, buf, btr, &fbr);
    *br = fbr;
    return (fr == FR_OK) ? LV_FS_RES_OK : LV_FS_RES_FS_ERR;
}

static lv_fs_res_t fs_write_cb(lv_fs_drv_t *drv, void *file_p, const void *buf, uint32_t btw, uint32_t *bw)
{
    (void)drv;
    epass_fs_file_t *fp = (epass_fs_file_t *)file_p;
    if (!fp || fp->is_rom) {
        return LV_FS_RES_DENIED;
    }
    UINT fbw = 0;
    FRESULT fr = f_write(&fp->fil, buf, btw, &fbw);
    if (bw) {
        *bw = fbw;
    }
    return (fr == FR_OK) ? LV_FS_RES_OK : LV_FS_RES_FS_ERR;
}

static lv_fs_res_t fs_seek_cb(lv_fs_drv_t *drv, void *file_p, uint32_t pos, lv_fs_whence_t whence)
{
    (void)drv;
    epass_fs_file_t *fp = (epass_fs_file_t *)file_p;
    if (!fp) {
        return LV_FS_RES_INV_PARAM;
    }
    if (fp->is_rom) {
        size_t target = 0;
        if (whence == LV_FS_SEEK_SET) {
            target = pos;
        } else if (whence == LV_FS_SEEK_CUR) {
            target = fp->rom_pos + pos;
        } else if (whence == LV_FS_SEEK_END) {
            target = fp->rom->size + pos;
        }
        if (target > fp->rom->size) {
            target = fp->rom->size;
        }
        fp->rom_pos = target;
        return LV_FS_RES_OK;
    }
    FSIZE_t new_pos = pos;
    if (whence == LV_FS_SEEK_CUR) {
        new_pos = f_tell(&fp->fil) + pos;
    } else if (whence == LV_FS_SEEK_END) {
        new_pos = f_size(&fp->fil) + pos;
    }
    return (f_lseek(&fp->fil, new_pos) == FR_OK) ? LV_FS_RES_OK : LV_FS_RES_FS_ERR;
}

static lv_fs_res_t fs_tell_cb(lv_fs_drv_t *drv, void *file_p, uint32_t *pos_p)
{
    (void)drv;
    epass_fs_file_t *fp = (epass_fs_file_t *)file_p;
    if (!fp || !pos_p) {
        return LV_FS_RES_INV_PARAM;
    }
    *pos_p = fp->is_rom ? (uint32_t)fp->rom_pos : (uint32_t)f_tell(&fp->fil);
    return LV_FS_RES_OK;
}

static void *fs_dir_open_cb(lv_fs_drv_t *drv, const char *path)
{
    (void)drv;
    if (!path) {
        return NULL;
    }
    char fpath[256];
    if (vfs_resolve_path(path, fpath, sizeof(fpath))) {
        epass_fs_dir_t *dp = (epass_fs_dir_t *)calloc(1, sizeof(*dp));
        if (!dp) {
            return NULL;
        }
        if (f_opendir(&dp->dir, fpath) == FR_OK) {
            dp->is_rom = false;
            return dp;
        }
        free(dp);
    }
    if (romfs_assets_has_dir(path)) {
        epass_fs_dir_t *dp = (epass_fs_dir_t *)calloc(1, sizeof(*dp));
        if (!dp) {
            return NULL;
        }
        dp->is_rom = true;
        snprintf(dp->rom_path, sizeof(dp->rom_path), "%s", path);
        dp->rom_cursor = 0U;
        return dp;
    }
    return NULL;
}

static lv_fs_res_t fs_dir_read_cb(lv_fs_drv_t *drv, void *rddir_p, char *fn, uint32_t fn_len)
{
    (void)drv;
    epass_fs_dir_t *dp = (epass_fs_dir_t *)rddir_p;
    if (!dp || !fn || fn_len == 0U) {
        return LV_FS_RES_INV_PARAM;
    }
    if (dp->is_rom) {
        char name[128];
        bool is_dir = false;
        if (!romfs_assets_list_dir(dp->rom_path, &dp->rom_cursor, name, sizeof(name), &is_dir)) {
            fn[0] = '\0';
            return LV_FS_RES_OK;
        }
        if (is_dir) {
            snprintf(fn, fn_len, "/%s", name);
        } else {
            snprintf(fn, fn_len, "%s", name);
        }
        return LV_FS_RES_OK;
    }
    FILINFO fno;
    FRESULT fr = f_readdir(&dp->dir, &fno);
    if (fr != FR_OK) {
        return LV_FS_RES_FS_ERR;
    }
    if (fno.fname[0] == '\0') {
        fn[0] = '\0';
        return LV_FS_RES_OK;
    }
    if (fno.fattrib & AM_DIR) {
        snprintf(fn, fn_len, "/%s", fno.fname);
    } else {
        snprintf(fn, fn_len, "%s", fno.fname);
    }
    return LV_FS_RES_OK;
}

static lv_fs_res_t fs_dir_close_cb(lv_fs_drv_t *drv, void *rddir_p)
{
    (void)drv;
    epass_fs_dir_t *dp = (epass_fs_dir_t *)rddir_p;
    if (dp) {
        if (!dp->is_rom) {
            f_closedir(&dp->dir);
        }
        free(dp);
    }
    return LV_FS_RES_OK;
}

void lv_fs_epass_init(void)
{
    static lv_fs_drv_t drv;
    lv_fs_drv_init(&drv);
    drv.letter = 'A';
    drv.cache_size = 0;
    drv.open_cb = fs_open_cb;
    drv.close_cb = fs_close_cb;
    drv.read_cb = fs_read_cb;
    drv.write_cb = fs_write_cb;
    drv.seek_cb = fs_seek_cb;
    drv.tell_cb = fs_tell_cb;
    drv.dir_open_cb = fs_dir_open_cb;
    drv.dir_read_cb = fs_dir_read_cb;
    drv.dir_close_cb = fs_dir_close_cb;
    lv_fs_drv_register(&drv);
}
