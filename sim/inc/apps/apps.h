#pragma once

typedef struct {
    int placeholder;
} apps_t;

int apps_try_launch_by_file(apps_t *apps, const char *working_dir, const char *basename);
