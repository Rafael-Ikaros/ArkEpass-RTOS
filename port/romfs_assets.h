#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    const char    *path;
    const uint8_t *data;
    size_t         size;
} romfs_entry_t;

const romfs_entry_t *romfs_assets_find(const char *path);
bool romfs_assets_has_dir(const char *path);
bool romfs_assets_list_dir(const char *dir_path, size_t *cursor,
                           char *name_out, size_t name_cap, bool *is_dir_out);
