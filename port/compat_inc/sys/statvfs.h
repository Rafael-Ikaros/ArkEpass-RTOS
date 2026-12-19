#pragma once
#include <stdint.h>

struct statvfs {
    unsigned long f_bsize;
    unsigned long f_frsize;
    uint64_t f_blocks;
    uint64_t f_bfree;
    uint64_t f_bavail;
};

static inline int statvfs(const char *path, struct statvfs *buf)
{
    (void)path;
    if (!buf) return -1;
    buf->f_bsize = 4096UL;
    buf->f_frsize = 4096UL;
    buf->f_blocks = 0ULL;
    buf->f_bfree = 0ULL;
    buf->f_bavail = 0ULL;
    return -1;
}
