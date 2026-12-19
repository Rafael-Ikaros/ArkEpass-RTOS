#pragma once

#include <stdint.h>

#define DT_UNKNOWN 0
#define DT_REG     8
#define DT_DIR     4

struct dirent {
    uint8_t d_type;
    char d_name[256];
};

typedef struct rtos_dir_s DIR;

DIR *opendir(const char *name);
struct dirent *readdir(DIR *dirp);
int closedir(DIR *dirp);
