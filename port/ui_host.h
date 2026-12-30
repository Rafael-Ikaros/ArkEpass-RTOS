#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

int      ui_host_start(void);
bool     ui_host_is_running(void);
uint32_t ui_host_get_heartbeat(void);
uint32_t ui_host_get_lv_heartbeat(void);
uint32_t ui_host_get_video_frames(void);
int      ui_host_get_video_status(void);
uint32_t ui_host_get_current_screen(void);
bool     ui_host_is_app_running(void);
void     ui_host_poll_ota_trial_confirm(void);
void   ui_host_show_screen(const char *name);
void   ui_host_inject_key(const char *key_name);
void   ui_host_print_status(void);
int    ui_host_reload_catalog(bool use_sd);
void   ui_host_set_landscape(bool landscape);
bool   ui_host_is_landscape(void);
bool   ui_host_is_rgb565(void);
bool   ui_host_is_boot_splash_active(void);
size_t ui_host_get_fb_bytes(void);
void   ui_host_bind_ui_layer(void);
void   ui_host_set_landscape_ui_strip(uint32_t x_start, uint32_t width);
void   ui_host_set_landscape_top_overlay(uint32_t bar_h, uint8_t alpha);
void   ui_host_set_portrait_video_cutout(uint32_t y_start, uint32_t height);
void   ui_host_release_bg_dma(void);
void   ui_host_restore_bg_dma(void);
