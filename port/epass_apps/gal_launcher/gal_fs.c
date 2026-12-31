/* File-system helpers for the Gal launcher.
 * Directory creation & file unlink use standard POSIX APIs exported by the
 * firmware; bulk writes reuse FatFs directly with the live port/ffconf.h ABI. */
#include "gal_fs.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* FatFs and the firmware POSIX wrapper both define a DIR typedef. The helper
 * never uses directory iteration, so rename FatFs' type in this TU to keep
 * unity builds (which also pull in <dirent.h>) compiling. */
#define DIR GAL_FATFS_DIR
#include "ff.h"
#undef DIR

/*
 * SAFETY: the FIL object is allocated by this .epapp but is filled in by the
 * firmware's f_open/f_read/f_write/f_close.  It must therefore use the exact
 * ffconf.h the firmware was built with (CMake force-includes port/ffconf.h).
 */
#if defined(__arm__)
#if FF_MAX_SS != 2048 || FF_FS_TINY != 0 || FF_USE_LFN != 3 || \
    FF_FS_REENTRANT != 1 || FF_FS_LOCK != 24 || FF_VOLUMES != 2 || \
    FF_FS_EXFAT != 1 || FF_USE_FASTSEEK != 1
#error "gal_fs.c must be compiled with the ArkEPass firmware FatFs configuration (port/ffconf.h)"
#endif
#endif
_Static_assert(sizeof(FIL) >= 2048,
               "FIL size mismatch: must build with ArkEPass port/ffconf.h (FF_MAX_SS=2048)");

/* The launcher is single-threaded.  FatFs' FIL is more than half a kilobyte
 * and the converted path is up to 600 bytes; keeping both off the UI task
 * stack avoids a stack overflow when a save is written from an LVGL callback. */
static char  s_fat_path[600];
static FIL   s_fat_file;

static bool to_fatfs_path(const char *path, char *out, size_t cap)
{
    const char *prefix = NULL;
    const char *rest = NULL;
    if (!path || !out || cap == 0) return false;
    if ((path[0] == '0' || path[0] == '1') && path[1] == ':') {
        int n = snprintf(out, cap, "%s", path);
        return n >= 0 && (size_t)n < cap;
    }
    if (strcmp(path, "/sd") == 0) {
        prefix = "0:"; rest = "";
    } else if (strncmp(path, "/sd/", 4) == 0) {
        prefix = "0:"; rest = path + 3;
    } else if (strcmp(path, "/mnt/epass-data") == 0) {
        prefix = "1:"; rest = "";
    } else if (strncmp(path, "/mnt/epass-data/", 16) == 0) {
        prefix = "1:"; rest = path + 15;
    } else {
        return false;
    }
    int n = snprintf(out, cap, "%s%s", prefix, rest);
    return n >= 0 && (size_t)n < cap;
}

void gal_fs_mkdir(const char *posix_path)
{
    if (!posix_path || !posix_path[0]) return;
    (void)mkdir(posix_path, 0777);
}

void gal_fs_unlink(const char *posix_path)
{
    if (!posix_path || !posix_path[0]) return;
    (void)unlink(posix_path);
}

static bool write_all(FIL *fp, const void *data, size_t len)
{
    const unsigned char *p = (const unsigned char *)data;
    size_t left = len;
    while (left > 0) {
        UINT chunk = left > 0x7FFFFFFFU ? 0x7FFFFFFFU : (UINT)left;
        UINT bw = 0;
        if (f_write(fp, p, chunk, &bw) != FR_OK || bw != chunk) {
            return false;
        }
        p += chunk;
        left -= chunk;
    }
    return true;
}

bool gal_fs_write(const char *posix_path, const void *data, size_t len)
{
    if (!to_fatfs_path(posix_path, s_fat_path, sizeof(s_fat_path))) return false;
    if (f_open(&s_fat_file, s_fat_path, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK)
        return false;
    bool ok = write_all(&s_fat_file, data, len);
    if (f_close(&s_fat_file) != FR_OK) ok = false;
    return ok;
}

bool gal_fs_read_at(const char *posix_path, size_t offset,
                    void *data, size_t len, size_t *out_len)
{
    if (out_len) *out_len = 0;
    FILE *fp = fopen(posix_path, "rb");
    if (!fp) return false;
    bool ok = true;
    size_t br = 0;
    if (offset > 0 && fseek(fp, (long)offset, SEEK_SET) != 0) ok = false;
    if (ok && len > 0) br = fread(data, 1, len, fp);
    if (fclose(fp) != 0) ok = false;
    if (out_len) *out_len = br;
    return ok;
}
