#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"
#include "bsp_timer.h"
#include "bsp_wdt.h"
#include "ffconf.h"
#include "romfs_assets.h"
#include "soft_clock.h"

extern int vfs_storage_sync_nand(void);
extern void epass_safe_reboot(void);

/* From ff.h / vfs_storage.h without colliding with POSIX DIR typedef */
extern bool vfs_resolve_path(const char *logical_path, char *out_fatfs_path, size_t out_sz);
extern bool rtos_fatfs_is_mounted_for(const char *fatfs_path, bool *read_only_out);
extern void *rtos_fatfs_dir_open(const char *fatfs_path);
extern int rtos_fatfs_dir_read(void *dir_handle, char *name_out, size_t name_sz, bool *is_dir_out);
extern void rtos_fatfs_dir_close(void *dir_handle);
extern int rtos_fatfs_stat(const char *fatfs_path, uint64_t *size_out, bool *is_dir_out);

/* Minimal FatFs FIL declaration matching ff.h layout would break modularity,
 * so keep file I/O using opaque heap FIL wrappers? No — ff.h only collides on DIR!
 * Define opaque FIL wrapper helpers or allocate FIL safely?
 * Even simpler: forward file ops to fatfs_file helpers in bridge? Let's keep FIL size inside bridge! */
#define VFS_FD_BASE 3
#define VFS_FD_MAX  32

typedef struct {
    bool in_use;
    bool is_rom;
    const romfs_entry_t *rom;
    size_t rom_pos;
    void *fat_fil;
} rtos_fd_t;

static rtos_fd_t s_fds[VFS_FD_MAX];
static SemaphoreHandle_t s_vfs_fd_mtx = NULL;

static void vfs_fd_lock(void)
{
    if (xTaskGetSchedulerState() != taskSCHEDULER_RUNNING) {
        return;
    }
    if (s_vfs_fd_mtx == NULL) {
        taskENTER_CRITICAL();
        if (s_vfs_fd_mtx == NULL) {
            s_vfs_fd_mtx = xSemaphoreCreateMutex();
        }
        taskEXIT_CRITICAL();
    }
    if (s_vfs_fd_mtx != NULL) {
        (void)xSemaphoreTake(s_vfs_fd_mtx, portMAX_DELAY);
    }
}

static void vfs_fd_unlock(void)
{
    if (s_vfs_fd_mtx != NULL && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
        (void)xSemaphoreGive(s_vfs_fd_mtx);
    }
}

extern void *rtos_fatfs_file_open(const char *fatfs_path, bool write, bool append, bool trunc);
extern void rtos_fatfs_file_close(void *fil);
extern int rtos_fatfs_file_read(void *fil, void *buf, size_t len);
extern int rtos_fatfs_file_write(void *fil, const void *buf, size_t len);
extern off_t rtos_fatfs_file_lseek(void *fil, off_t off, int whence);
extern uint64_t rtos_fatfs_file_size(void *fil);
extern int rtos_fatfs_mkdir(const char *fatfs_path);
extern int rtos_fatfs_unlink(const char *fatfs_path);
extern int rtos_fatfs_rename(const char *old_fatfs, const char *new_fatfs);

static int fd_alloc_and_bind(bool is_rom, const romfs_entry_t *rom, void *fat_fil)
{
    vfs_fd_lock();
    for (int i = 0; i < VFS_FD_MAX; i++) {
        if (!s_fds[i].in_use) {
            memset(&s_fds[i], 0, sizeof(s_fds[i]));
            s_fds[i].in_use = true;
            s_fds[i].is_rom = is_rom;
            s_fds[i].rom = rom;
            s_fds[i].rom_pos = 0;
            s_fds[i].fat_fil = fat_fil;
            vfs_fd_unlock();
            return i + VFS_FD_BASE;
        }
    }
    vfs_fd_unlock();
    return -1;
}

static bool fd_snapshot(int fd, rtos_fd_t *out)
{
    int idx = fd - VFS_FD_BASE;
    if (idx < 0 || idx >= VFS_FD_MAX || !out) {
        return false;
    }
    vfs_fd_lock();
    bool ok = s_fds[idx].in_use;
    if (ok) {
        *out = s_fds[idx];
    }
    vfs_fd_unlock();
    return ok;
}

int rtos_vfs_open(const char *path, int flags)
{
    if (!path || !path[0]) {
        errno = EINVAL;
        return -1;
    }

    bool write = ((flags & O_ACCMODE) != O_RDONLY);
    bool append = ((flags & O_APPEND) != 0);
    bool trunc = ((flags & O_TRUNC) != 0);

    char fpath[256];
    if (vfs_resolve_path(path, fpath, sizeof(fpath))) {
        bool ro = false;
        if (rtos_fatfs_is_mounted_for(fpath, &ro)) {
            if (write && ro) {
                errno = EROFS;
                return -1;
            }
            void *fil = rtos_fatfs_file_open(fpath, write, append, trunc);
            if (fil) {
                int fd = fd_alloc_and_bind(false, NULL, fil);
                if (fd < 0) {
                    rtos_fatfs_file_close(fil);
                    errno = ENFILE;
                    return -1;
                }
                return fd;
            }
        }
    }

    if (!write) {
        const romfs_entry_t *rom = romfs_assets_find(path);
        if (rom) {
            int fd = fd_alloc_and_bind(true, rom, NULL);
            if (fd < 0) {
                errno = ENFILE;
                return -1;
            }
            return fd;
        }
    }

    errno = ENOENT;
    return -1;
}

int rtos_vfs_close(int fd)
{
    int idx = fd - VFS_FD_BASE;
    if (idx < 0 || idx >= VFS_FD_MAX) {
        errno = EBADF;
        return -1;
    }
    vfs_fd_lock();
    if (!s_fds[idx].in_use) {
        vfs_fd_unlock();
        errno = EBADF;
        return -1;
    }
    void *fat_fil = s_fds[idx].is_rom ? NULL : s_fds[idx].fat_fil;
    memset(&s_fds[idx], 0, sizeof(s_fds[idx]));
    vfs_fd_unlock();
    if (fat_fil) {
        rtos_fatfs_file_close(fat_fil);
    }
    return 0;
}

int rtos_vfs_read(int fd, void *buf, size_t count)
{
    int idx = fd - VFS_FD_BASE;
    if (idx < 0 || idx >= VFS_FD_MAX || !buf) {
        errno = EBADF;
        return -1;
    }
    vfs_fd_lock();
    if (!s_fds[idx].in_use) {
        vfs_fd_unlock();
        errno = EBADF;
        return -1;
    }
    if (s_fds[idx].is_rom) {
        const romfs_entry_t *rom = s_fds[idx].rom;
        size_t pos = s_fds[idx].rom_pos;
        size_t rem = (pos < rom->size) ? (rom->size - pos) : 0U;
        size_t n = (count < rem) ? count : rem;
        if (n > 0U) {
            memcpy(buf, rom->data + pos, n);
            s_fds[idx].rom_pos = pos + n;
        }
        vfs_fd_unlock();
        return (int)n;
    }
    void *fat_fil = s_fds[idx].fat_fil;
    vfs_fd_unlock();
    return rtos_fatfs_file_read(fat_fil, buf, count);
}

int rtos_vfs_write(int fd, const void *buf, size_t count)
{
    rtos_fd_t snap;
    if (!buf || !fd_snapshot(fd, &snap)) {
        errno = EBADF;
        return -1;
    }
    if (snap.is_rom) {
        errno = EROFS;
        return -1;
    }
    return rtos_fatfs_file_write(snap.fat_fil, buf, count);
}

off_t rtos_vfs_lseek(int fd, off_t offset, int whence)
{
    int idx = fd - VFS_FD_BASE;
    if (idx < 0 || idx >= VFS_FD_MAX) {
        errno = EBADF;
        return (off_t)-1;
    }
    vfs_fd_lock();
    if (!s_fds[idx].in_use) {
        vfs_fd_unlock();
        errno = EBADF;
        return (off_t)-1;
    }
    if (s_fds[idx].is_rom) {
        off_t base = 0;
        if (whence == SEEK_CUR) base = (off_t)s_fds[idx].rom_pos;
        else if (whence == SEEK_END) base = (off_t)s_fds[idx].rom->size;
        else if (whence != SEEK_SET) {
            vfs_fd_unlock();
            errno = EINVAL;
            return (off_t)-1;
        }
        off_t next = base + offset;
        if (next < 0) {
            vfs_fd_unlock();
            errno = EINVAL;
            return (off_t)-1;
        }
        if ((size_t)next > s_fds[idx].rom->size) next = (off_t)s_fds[idx].rom->size;
        s_fds[idx].rom_pos = (size_t)next;
        vfs_fd_unlock();
        return next;
    }
    void *fat_fil = s_fds[idx].fat_fil;
    vfs_fd_unlock();
    return rtos_fatfs_file_lseek(fat_fil, offset, whence);
}

int rtos_vfs_fstat(int fd, struct stat *st)
{
    rtos_fd_t snap;
    if (!st || !fd_snapshot(fd, &snap)) {
        errno = EBADF;
        return -1;
    }
    memset(st, 0, sizeof(*st));
    st->st_mode = S_IFREG | 0644;
    if (snap.is_rom) {
        st->st_size = (off_t)snap.rom->size;
    } else {
        st->st_size = (off_t)rtos_fatfs_file_size(snap.fat_fil);
    }
    return 0;
}

int _stat(const char *path, struct stat *st)
{
    if (!path || !st) {
        errno = EINVAL;
        return -1;
    }
    memset(st, 0, sizeof(*st));

    char fpath[256];
    if (vfs_resolve_path(path, fpath, sizeof(fpath)) && rtos_fatfs_is_mounted_for(fpath, NULL)) {
        uint64_t fsz = 0;
        bool is_dir = false;
        if (rtos_fatfs_stat(fpath, &fsz, &is_dir) == 0) {
            st->st_mode = is_dir ? (S_IFDIR | 0755) : (S_IFREG | 0644);
            st->st_size = (off_t)fsz;
            return 0;
        }
    }

    const romfs_entry_t *rom = romfs_assets_find(path);
    if (rom) {
        st->st_mode = S_IFREG | 0444;
        st->st_size = (off_t)rom->size;
        return 0;
    }
    if (romfs_assets_has_dir(path)) {
        st->st_mode = S_IFDIR | 0555;
        st->st_size = 0;
        return 0;
    }

    errno = ENOENT;
    return -1;
}

int stat(const char *path, struct stat *st)
{
    return _stat(path, st);
}

int lstat(const char *path, struct stat *st)
{
    return _stat(path, st);
}

int mkdir(const char *path, mode_t mode)
{
    (void)mode;
    char fpath[256];
    bool ro = true;
    if (!path || !vfs_resolve_path(path, fpath, sizeof(fpath)) ||
        !rtos_fatfs_is_mounted_for(fpath, &ro) || ro) {
        errno = EROFS;
        return -1;
    }
    if (rtos_fatfs_mkdir(fpath) != 0) {
        errno = EIO;
        return -1;
    }
    return 0;
}

int access(const char *path, int mode)
{
    struct stat st;
    if (_stat(path, &st) != 0) {
        return -1;
    }
    if ((mode & W_OK) != 0) {
        char fpath[256];
        bool ro = true;
        if (!vfs_resolve_path(path, fpath, sizeof(fpath)) ||
            !rtos_fatfs_is_mounted_for(fpath, &ro) || ro) {
            errno = EROFS;
            return -1;
        }
    }
    return 0;
}

struct rtos_dir_s {
    void *fat_dir;
    bool  is_rom;
    char  rom_path[256];
    size_t rom_cursor;
    struct dirent ent;
};

DIR *opendir(const char *name)
{
    if (!name) {
        errno = EINVAL;
        return NULL;
    }
    char fpath[256];
    if (vfs_resolve_path(name, fpath, sizeof(fpath)) &&
        rtos_fatfs_is_mounted_for(fpath, NULL)) {
        void *fd = rtos_fatfs_dir_open(fpath);
        if (fd) {
            DIR *d = (DIR *)calloc(1, sizeof(DIR));
            if (!d) {
                rtos_fatfs_dir_close(fd);
                errno = ENOMEM;
                return NULL;
            }
            d->fat_dir = fd;
            return d;
        }
    }
    if (romfs_assets_has_dir(name)) {
        DIR *d = (DIR *)calloc(1, sizeof(DIR));
        if (!d) {
            errno = ENOMEM;
            return NULL;
        }
        d->is_rom = true;
        snprintf(d->rom_path, sizeof(d->rom_path), "%s", name);
        d->rom_cursor = 0U;
        return d;
    }
    errno = ENOENT;
    return NULL;
}

struct dirent *readdir(DIR *dirp)
{
    if (!dirp) {
        return NULL;
    }
    bool is_dir = false;
    if (dirp->is_rom) {
        if (!romfs_assets_list_dir(dirp->rom_path, &dirp->rom_cursor,
                                   dirp->ent.d_name, sizeof(dirp->ent.d_name), &is_dir)) {
            return NULL;
        }
        dirp->ent.d_type = is_dir ? DT_DIR : DT_REG;
        return &dirp->ent;
    }
    if (!dirp->fat_dir) {
        return NULL;
    }
    if (rtos_fatfs_dir_read(dirp->fat_dir, dirp->ent.d_name,
                            sizeof(dirp->ent.d_name), &is_dir) != 0) {
        return NULL;
    }
    dirp->ent.d_type = is_dir ? DT_DIR : DT_REG;
    return &dirp->ent;
}

int closedir(DIR *dirp)
{
    if (!dirp) {
        return -1;
    }
    if (dirp->fat_dir) {
        rtos_fatfs_dir_close(dirp->fat_dir);
    }
    free(dirp);
    return 0;
}

int usleep(useconds_t usec)
{
    uint32_t ms = (uint32_t)(usec / 1000U);
    uint32_t rem = (uint32_t)(usec % 1000U);
    if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING && ms > 0U) {
        vTaskDelay(pdMS_TO_TICKS(ms));
        /* Avoid busy-waiting sub-ms remainder after a multi-ms RTOS sleep */
        if (ms == 1U && rem > 0U) {
            bsp_udelay(rem);
        }
        return 0;
    }
    if (ms > 0U) {
        bsp_udelay(ms * 1000U);
    }
    if (rem > 0U) {
        bsp_udelay(rem);
    }
    return 0;
}

int _gettimeofday(struct timeval *tv, void *tz)
{
    (void)tz;
    if (!tv) {
        errno = EINVAL;
        return -1;
    }
    if (soft_clock_is_set()) {
        uint64_t now_us = bsp_timer_get_us64();
        tv->tv_sec = (time_t)soft_clock_get_epoch_at(now_us);
        tv->tv_usec = (suseconds_t)(now_us % 1000000ULL);
    } else {
        tv->tv_sec = 0;
        tv->tv_usec = 0;
    }
    return 0;
}

_Static_assert(CLOCK_MONOTONIC != CLOCK_REALTIME, "CLOCK_MONOTONIC must differ from CLOCK_REALTIME");

int clock_gettime(clockid_t clk_id, struct timespec *tp)
{
    if (!tp) {
        errno = EINVAL;
        return -1;
    }
    uint64_t now_us = bsp_timer_get_us64();
    if (clk_id == CLOCK_MONOTONIC) {
        tp->tv_sec = (time_t)(now_us / 1000000ULL);
        tp->tv_nsec = (long)((now_us % 1000000ULL) * 1000ULL);
        return 0;
    }
    if (clk_id == CLOCK_REALTIME && soft_clock_is_set()) {
        tp->tv_sec = (time_t)soft_clock_get_epoch_at(now_us);
        tp->tv_nsec = (long)((now_us % 1000000ULL) * 1000ULL);
        return 0;
    }
    tp->tv_sec = (time_t)(now_us / 1000000ULL);
    tp->tv_nsec = (long)((now_us % 1000000ULL) * 1000ULL);
    return 0;
}

int clock_nanosleep(clockid_t clock_id, int flags,
                    const struct timespec *rqtp, struct timespec *rmtp)
{
    (void)clock_id;
    (void)rmtp;
    if (!rqtp) {
        return EINVAL;
    }
    uint64_t req_us = (uint64_t)rqtp->tv_sec * 1000000ULL + (uint64_t)(rqtp->tv_nsec / 1000L);
    if ((flags & TIMER_ABSTIME) != 0) {
        uint64_t now_us = bsp_timer_get_us64();
        if (req_us <= now_us) {
            return 0;
        }
        req_us -= now_us;
    }
    usleep((useconds_t)req_us);
    return 0;
}

int nanosleep(const struct timespec *rqtp, struct timespec *rmtp)
{
    return clock_nanosleep(CLOCK_MONOTONIC, 0, rqtp, rmtp);
}

int _unlink(const char *path)
{
    char fpath[256];
    bool ro = true;
    if (!path || !vfs_resolve_path(path, fpath, sizeof(fpath)) ||
        !rtos_fatfs_is_mounted_for(fpath, &ro) || ro) {
        errno = ENOENT;
        return -1;
    }
    if (rtos_fatfs_unlink(fpath) != 0) {
        errno = ENOENT;
        return -1;
    }
    return 0;
}

int unlink(const char *path)
{
    return _unlink(path);
}

int rename(const char *oldpath, const char *newpath)
{
    char f_old[256], f_new[256];
    bool ro = true;
    if (!oldpath || !newpath ||
        !vfs_resolve_path(oldpath, f_old, sizeof(f_old)) ||
        !vfs_resolve_path(newpath, f_new, sizeof(f_new)) ||
        !rtos_fatfs_is_mounted_for(f_new, &ro) || ro) {
        errno = EROFS;
        return -1;
    }
    if (rtos_fatfs_rename(f_old, f_new) != 0) {
        errno = EIO;
        return -1;
    }
    return 0;
}

char *realpath(const char *path, char *resolved_path)
{
    if (!path || !path[0]) {
        errno = EINVAL;
        return NULL;
    }
    char norm[256];
    size_t out_len = 0;
    const char *p = path;
    if (p[0] == 'A' && p[1] == ':') {
        p += 2;
    }
    if (p[0] != '/') {
        norm[out_len++] = '/';
    }
    while (*p && out_len + 2U < sizeof(norm)) {
        if (*p == '/') {
            if (out_len == 0U || norm[out_len - 1U] != '/') {
                norm[out_len++] = '/';
            }
            p++;
            continue;
        }
        if (p[0] == '.' && (p[1] == '/' || p[1] == '\0')) {
            p += (p[1] == '/') ? 2 : 1;
            continue;
        }
        if (p[0] == '.' && p[1] == '.' && (p[2] == '/' || p[2] == '\0')) {
            if (out_len > 1U) {
                out_len--;
                while (out_len > 1U && norm[out_len - 1U] != '/') {
                    out_len--;
                }
            }
            p += (p[2] == '/') ? 3 : 2;
            continue;
        }
        while (*p && *p != '/' && out_len + 1U < sizeof(norm)) {
            norm[out_len++] = *p++;
        }
    }
    if (out_len > 1U && norm[out_len - 1U] == '/') {
        out_len--;
    }
    norm[out_len] = '\0';

    struct stat st;
    if (_stat(norm, &st) != 0) {
        return NULL;
    }
    char *dst = resolved_path ? resolved_path : (char *)malloc(out_len + 1U);
    if (!dst) {
        errno = ENOMEM;
        return NULL;
    }
    memcpy(dst, norm, out_len + 1U);
    return dst;
}

ssize_t readlink(const char *path, char *buf, size_t bufsiz)
{
    if (!path || !buf || bufsiz == 0U) {
        errno = EINVAL;
        return -1;
    }
    if (strcmp(path, "/proc/self/exe") == 0) {
        const char *exe = "/root/apps/quick_start/quick_start";
        size_t n = strlen(exe);
        if (n > bufsiz) n = bufsiz;
        memcpy(buf, exe, n);
        return (ssize_t)n;
    }
    errno = ENOENT;
    return -1;
}

char *getcwd(char *buf, size_t size)
{
    const char *cwd = "/root";
    size_t n = strlen(cwd) + 1U;
    if (buf) {
        if (size < n) {
            errno = ERANGE;
            return NULL;
        }
        memcpy(buf, cwd, n);
        return buf;
    }
    char *p = (char *)malloc(n);
    if (p) memcpy(p, cwd, n);
    return p;
}

void sync(void)
{
    (void)vfs_storage_sync_nand();
}

int reboot(int cmd)
{
    (void)cmd;
    epass_safe_reboot();
    return 0;
}

/*
 * Ubuntu arm-none-eabi newlib is built without _WANT_IO_C99_FORMATS, so %zu/%zd/%zx
 * print literal "zu"/"zd"/"zx". On ARM32 (ARM926EJ-S), size_t == unsigned long (32-bit),
 * so rewriting %[flags/width/prec]z[duixXo] -> %[flags/width/prec]l[duixXo] fixes C99 %z
 * globally across printf, fprintf, snprintf, vsnprintf, and lv_snprintf.
 */
static const char *rewrite_z_fmt(const char *fmt, char *buf, size_t cap)
{
    if (!fmt || !strchr(fmt, 'z') || !strchr(fmt, '%')) {
        return fmt;
    }
    size_t out = 0;
    const char *p = fmt;
    bool changed = false;
    while (*p && out + 1U < cap) {
        if (*p != '%') {
            buf[out++] = *p++;
            continue;
        }
        buf[out++] = *p++;
        if (*p == '%' && out + 1U < cap) {
            buf[out++] = *p++;
            continue;
        }
        /* Copy flags, width, and precision */
        while (*p && (strchr("-+ #0123456789.*", *p) != NULL) && out + 1U < cap) {
            buf[out++] = *p++;
        }
        if (*p == 'z' && p[1] && strchr("duixXo", p[1]) != NULL && out + 1U < cap) {
            buf[out++] = 'l';
            p++;
            changed = true;
        }
    }
    buf[out] = '\0';
    return changed ? buf : fmt;
}

extern int __real__svfprintf_r(struct _reent *ptr, FILE *fp, const char *fmt, va_list ap);
extern int __real__vfprintf_r(struct _reent *ptr, FILE *fp, const char *fmt, va_list ap);

int __wrap__svfprintf_r(struct _reent *ptr, FILE *fp, const char *fmt, va_list ap)
{
    char tmp[256];
    return __real__svfprintf_r(ptr, fp, rewrite_z_fmt(fmt, tmp, sizeof(tmp)), ap);
}

int __wrap__vfprintf_r(struct _reent *ptr, FILE *fp, const char *fmt, va_list ap)
{
    char tmp[256];
    return __real__vfprintf_r(ptr, fp, rewrite_z_fmt(fmt, tmp, sizeof(tmp)), ap);
}
