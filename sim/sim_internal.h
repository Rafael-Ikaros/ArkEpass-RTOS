#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "bsp_lradc.h"

typedef struct {
    const char *theme;           /* NULL = keep existing syscfg, or theme id ("rhine"/"prts"/...) / numeric idx */
    int         boot_style;      /* -1 = keep existing syscfg, 0 or 1 */
    bool        fel_first_boot;  /* Reset onboarding_done=0, first_boot_anim_done=0, hw_configured=1 */
    bool        ota_upgrade_boot; /* Simulate OTA upgrade to v1.5.0 (one-time startup ceremony) */
    bool        headless;        /* Pure offscreen memory compositor (no SDL2 window) */
    const char *record_path;     /* Optional MP4 recording path (720x1280 @ 30fps) */
    double      duration_sec;    /* >0: graceful exit after N seconds */
    const char *script;          /* Optional automation script: "wait:2500,key:4,theme:2,..." */
    const char *nand_dir;        /* Virtual SPI-NAND root (default: build-sim/sim_nand) */
    const char *sd_dir;          /* Virtual TF/SD root (default: build-sim/sim_sd) */
    const char *repo_root;       /* Repo root for syncing assets/theme_packs/ */
} sim_config_t;

extern sim_config_t g_sim_cfg;

/* Global stop / exit coordination */
void sim_request_quit(void);
bool sim_should_quit(void);

/* Virtual storage initialization & host path mapping */
int  sim_vfs_setup(const char *nand_dir, const char *sd_dir, const char *repo_root);
bool sim_vfs_map_host_path(const char *logical_path, char *out_host, size_t out_sz);

/* Display compositor, SDL2 window & FFmpeg recorder */
int  sim_disp_start(bool headless, const char *record_path);
void sim_disp_stop(void);
void sim_disp_present_video_rgba(const uint8_t *rgba, uint32_t w, uint32_t h);
void sim_disp_compose_and_present(void);
void sim_disp_poll_events(void);
bool sim_disp_save_screenshot(const char *out_bmp_or_ppm);

/* Key & script input */
void sim_key_set_held(epass_key_t key, bool down);
void sim_key_pulse(epass_key_t key, uint32_t hold_ms);
void sim_script_start(const char *script);
void sim_script_stop(void);
