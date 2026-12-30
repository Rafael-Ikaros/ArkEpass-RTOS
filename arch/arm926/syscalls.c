#include <errno.h>
#include <reent.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include "FreeRTOS.h"
#include "task.h"
#include "arm926_mem.h"
#include "bsp_timer.h"
#include "bsp_uart.h"

extern uint8_t __heap_start__[];
extern uint8_t __heap_end__[];
extern uint8_t __dma_pool_start__[];
extern uint8_t __dma_pool_end__[];

static uint8_t *s_heap_brk = NULL;
static volatile size_t s_heap_min_free = 0U;
static volatile bool   s_heap_min_inited = false;

static inline uint8_t *runtime_heap_end(void)
{
    return g_arm926_heap_end ? (uint8_t *)g_arm926_heap_end : __heap_end__;
}

void *_sbrk(ptrdiff_t incr)
{
    uint8_t *prev;
    uint8_t *hend = runtime_heap_end();

    if (s_heap_brk == NULL) {
        s_heap_brk = __heap_start__;
    }
    if ((incr > 0 && (uintptr_t)(hend - s_heap_brk) < (uintptr_t)incr) ||
        (incr < 0 && (uintptr_t)(s_heap_brk - __heap_start__) < (uintptr_t)(-incr))) {
        errno = ENOMEM;
        return (void *)-1;
    }
    prev = s_heap_brk;
    s_heap_brk += incr;
    size_t rem = (hend > s_heap_brk) ? (size_t)(hend - s_heap_brk) : 0U;
    if (!s_heap_min_inited || rem < s_heap_min_free) {
        s_heap_min_free = rem;
        s_heap_min_inited = true;
    }
    return prev;
}

size_t bsp_heap_total_bytes(void)
{
    uint8_t *hend = runtime_heap_end();
    return (hend > __heap_start__) ? (size_t)(hend - __heap_start__) : 0U;
}

size_t bsp_heap_used_bytes(void)
{
    if (s_heap_brk == NULL) {
        return 0;
    }
    return (size_t)(s_heap_brk - __heap_start__);
}

size_t bsp_heap_free_bytes(void)
{
    size_t total = bsp_heap_total_bytes();
    size_t used  = bsp_heap_used_bytes();
    return (total > used) ? (total - used) : 0U;
}

size_t bsp_heap_min_free_bytes(void)
{
    if (!s_heap_min_inited) {
        return bsp_heap_free_bytes();
    }
    return s_heap_min_free;
}

void __malloc_lock(struct _reent *r)
{
    (void)r;
    if (xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
        vTaskSuspendAll();
    }
}

void __malloc_unlock(struct _reent *r)
{
    (void)r;
    if (xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
        (void)xTaskResumeAll();
    }
}

void __env_lock(struct _reent *r)
{
    __malloc_lock(r);
}

void __env_unlock(struct _reent *r)
{
    __malloc_unlock(r);
}

extern int rtos_vfs_open(const char *path, int flags);
extern int rtos_vfs_close(int fd);
extern int rtos_vfs_read(int fd, void *buf, size_t count);
extern int rtos_vfs_write(int fd, const void *buf, size_t count);
extern off_t rtos_vfs_lseek(int fd, off_t offset, int whence);
extern int rtos_vfs_fstat(int fd, struct stat *st);

int _write(int fd, const void *buf, size_t count)
{
    const char *p = (const char *)buf;
    size_t i;

    if (fd == STDOUT_FILENO || fd == STDERR_FILENO) {
        for (i = 0; i < count; i++) {
            if (p[i] == '\n') {
                bsp_uart0_putc('\r');
            }
            bsp_uart0_putc(p[i]);
        }
        return (int)count;
    }
    if (fd >= 3) {
        return rtos_vfs_write(fd, buf, count);
    }
    errno = EBADF;
    return -1;
}

int _read(int fd, void *buf, size_t count)
{
    char *p = (char *)buf;
    size_t i = 0;

    if (fd == STDIN_FILENO) {
        if (count == 0) {
            return 0;
        }
        p[i++] = (char)bsp_uart0_getc_blocking();
        return (int)i;
    }
    if (fd >= 3) {
        return rtos_vfs_read(fd, buf, count);
    }
    errno = EBADF;
    return -1;
}

int _open(const char *path, int flags, ...)
{
    return rtos_vfs_open(path, flags);
}

int _close(int fd)
{
    return rtos_vfs_close(fd);
}

int _fstat(int fd, struct stat *st)
{
    if (fd == STDIN_FILENO || fd == STDOUT_FILENO || fd == STDERR_FILENO) {
        st->st_mode = S_IFCHR;
        return 0;
    }
    if (fd >= 3) {
        return rtos_vfs_fstat(fd, st);
    }
    errno = EBADF;
    return -1;
}

int _isatty(int fd)
{
    return (fd == STDIN_FILENO || fd == STDOUT_FILENO || fd == STDERR_FILENO) ? 1 : 0;
}

off_t _lseek(int fd, off_t offset, int whence)
{
    if (fd >= 3) {
        return rtos_vfs_lseek(fd, offset, whence);
    }
    errno = ESPIPE;
    return (off_t)-1;
}

int _kill(int pid, int sig)
{
    (void)pid;
    (void)sig;
    errno = EINVAL;
    return -1;
}

int _getpid(void)
{
    return 1;
}

void _exit(int status)
{
    (void)status;
    bsp_panic("C runtime _exit/abort");
    for (;;) {
        uint32_t zero = 0;
        __asm volatile ("mcr p15, 0, %0, c7, c0, 4" :: "r"(zero) : "memory");
    }
}

__attribute__((weak)) int _gettimeofday(struct timeval *tv, void *tz)
{
    uint64_t us;

    (void)tz;
    if (tv != NULL) {
        us = bsp_timer_get_us64();
        tv->tv_sec = (time_t)(us / 1000000ULL);
        tv->tv_usec = (suseconds_t)(us % 1000000ULL);
    }
    return 0;
}

void _init(void) {}
void _fini(void) {}
