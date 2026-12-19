#pragma once

#include <stdbool.h>
#include <stdint.h>

int  ui_host_start(void);
bool ui_host_is_running(void);
void ui_host_show_screen(const char *name);
void ui_host_inject_key(const char *key_name);
void ui_host_print_status(void);
int  ui_host_reload_catalog(bool use_sd);
