#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ff.h"
#include "vfs_storage.h"

/* Opaque bridge isolating FatFs DIR typedef from POSIX <dirent.h>. */

bool rtos_fatfs_is_mounted_for(const char *fatfs_path, bool *read_only_out)
{
    vfs_status_t st;
    vfs_storage_get_status(&st);
    if (fatfs_path[0] == '0' && fatfs_path[1] == ':') {
        if (read_only_out) *read_only_out = false;
        return st.sd_mounted;
    }
    if (fatfs_path[0] == '1' && fatfs_path[1] == ':') {
        if (read_only_out) *read_only_out = st.nand_read_only;
        return st.nand_mounted;
    }
    return false;
}

void *rtos_fatfs_dir_open(const char *fatfs_path)
{
    DIR *d = (DIR *)calloc(1, sizeof(DIR));
    if (!d) {
        return NULL;
    }
    if (f_opendir(d, fatfs_path) != FR_OK) {
        free(d);
        return NULL;
    }
    return d;
}

int rtos_fatfs_dir_read(void *dir_handle, char *name_out, size_t name_sz, bool *is_dir_out)
{
    FILINFO fno;
    DIR *d = (DIR *)dir_handle;
    if (!d || f_readdir(d, &fno) != FR_OK || fno.fname[0] == '\0') {
        return -1;
    }
    snprintf(name_out, name_sz, "%s", fno.fname);
    if (is_dir_out) {
        *is_dir_out = (fno.fattrib & AM_DIR) != 0;
    }
    return 0;
}

void rtos_fatfs_dir_close(void *dir_handle)
{
    DIR *d = (DIR *)dir_handle;
    if (d) {
        f_closedir(d);
        free(d);
    }
}

int rtos_fatfs_stat(const char *fatfs_path, uint64_t *size_out, bool *is_dir_out)
{
    FILINFO fno;
    /* FatFs f_stat fails on root path like "0:/"; treat volume root as dir */
    size_t len = strlen(fatfs_path);
    if ((len == 2U || (len == 3U && fatfs_path[2] == '/')) &&
        (fatfs_path[0] == '0' || fatfs_path[0] == '1') && fatfs_path[1] == ':') {
        if (size_out) *size_out = 0;
        if (is_dir_out) *is_dir_out = true;
        return 0;
    }
    if (f_stat(fatfs_path, &fno) != FR_OK) {
        return -1;
    }
    if (size_out) *size_out = (uint64_t)fno.fsize;
    if (is_dir_out) *is_dir_out = (fno.fattrib & AM_DIR) != 0;
    return 0;
}

void *rtos_fatfs_file_open(const char *fatfs_path, bool write, bool append, bool trunc)
{
    FIL *fil = (FIL *)calloc(1, sizeof(FIL));
    if (!fil) {
        return NULL;
    }
    BYTE mode = FA_READ;
    if (write) {
        if (trunc) {
            mode = FA_CREATE_ALWAYS | FA_WRITE | FA_READ;
        } else if (append) {
            mode = FA_OPEN_APPEND | FA_WRITE | FA_READ;
        } else {
            mode = FA_OPEN_ALWAYS | FA_WRITE | FA_READ;
        }
    }
    if (f_open(fil, fatfs_path, mode) != FR_OK) {
        free(fil);
        return NULL;
    }
    return fil;
}

void rtos_fatfs_file_close(void *fil_p)
{
    FIL *fil = (FIL *)fil_p;
    if (fil) {
        bool was_write = (fil->flag & FA_WRITE) != 0U;
        if (was_write) {
            (void)f_sync(fil);
        }
        f_close(fil);
        free(fil);
        if (was_write) {
            (void)vfs_storage_sync_nand();
            vfs_storage_invalidate_free_cache();
        }
    }
}

int rtos_fatfs_file_read(void *fil_p, void *buf, size_t len)
{
    FIL *fil = (FIL *)fil_p;
    UINT br = 0;
    if (!fil || f_read(fil, buf, (UINT)len, &br) != FR_OK) {
        return -1;
    }
    return (int)br;
}

int rtos_fatfs_file_write(void *fil_p, const void *buf, size_t len)
{
    FIL *fil = (FIL *)fil_p;
    UINT bw = 0;
    if (!fil || f_write(fil, buf, (UINT)len, &bw) != FR_OK) {
        return -1;
    }
    return (int)bw;
}

off_t rtos_fatfs_file_lseek(void *fil_p, off_t off, int whence)
{
    FIL *fil = (FIL *)fil_p;
    if (!fil) {
        return (off_t)-1;
    }
    FSIZE_t base = 0;
    if (whence == 1 /* SEEK_CUR */) base = f_tell(fil);
    else if (whence == 2 /* SEEK_END */) base = f_size(fil);
    else if (whence != 0 /* SEEK_SET */) return (off_t)-1;

    FSIZE_t target = (FSIZE_t)((off_t)base + off);
    if (f_lseek(fil, target) != FR_OK) {
        return (off_t)-1;
    }
    return (off_t)f_tell(fil);
}

uint64_t rtos_fatfs_file_size(void *fil_p)
{
    FIL *fil = (FIL *)fil_p;
    return fil ? (uint64_t)f_size(fil) : 0ULL;
}

int rtos_fatfs_mkdir(const char *fatfs_path)
{
    FRESULT fr = f_mkdir(fatfs_path);
    if (fr == FR_OK && fatfs_path && fatfs_path[0] == '1') {
        (void)vfs_storage_sync_nand();
    }
    return (fr == FR_OK || fr == FR_EXIST) ? 0 : -1;
}

int rtos_fatfs_unlink(const char *fatfs_path)
{
    FRESULT fr = f_unlink(fatfs_path);
    if (fr == FR_OK) {
        if (fatfs_path && fatfs_path[0] == '1') {
            (void)vfs_storage_sync_nand();
        }
        vfs_storage_invalidate_free_cache();
    }
    return (fr == FR_OK) ? 0 : -1;
}

int rtos_fatfs_rename(const char *old_fatfs, const char *new_fatfs)
{
    FRESULT fr = f_rename(old_fatfs, new_fatfs);
    if (fr == FR_OK) {
        if ((old_fatfs && old_fatfs[0] == '1') || (new_fatfs && new_fatfs[0] == '1')) {
            (void)vfs_storage_sync_nand();
        }
        vfs_storage_invalidate_free_cache();
    }
    return (fr == FR_OK) ? 0 : -1;
}
