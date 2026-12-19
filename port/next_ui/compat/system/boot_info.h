#pragma once

typedef struct {
    char model[128];
    char cmdline[4096];
} boot_info_t;

void boot_info_load(boot_info_t *info);
