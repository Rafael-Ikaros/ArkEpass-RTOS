#pragma once

#include_next <sys/stat.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef S_ISLNK
#define S_ISLNK(m) 0
#endif

int lstat(const char *path, struct stat *st);

#ifdef __cplusplus
}
#endif
