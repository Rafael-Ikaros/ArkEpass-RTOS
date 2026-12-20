#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SYSCFG_MAGIC            0x3147464353415045ULL /* "EPASCFG1" */
#define SYSCFG_VERSION          1U

typedef enum {
    EPASS_BOARD_REV_0_2  = 0,
    EPASS_BOARD_REV_0_3  = 1,
    EPASS_BOARD_REV_0_5  = 2,
    EPASS_BOARD_REV_0_6  = 3,
    EPASS_BOARD_REV_B0_1 = 4, /* 保资 10" 电子价签 (F1C200s + SSD2828 + XR819) */
} epass_board_rev_t;

typedef enum {
    EPASS_SCREEN_LAOWU         = 0,
    EPASS_SCREEN_HSD           = 1,
    EPASS_SCREEN_BOE           = 2,
    EPASS_SCREEN_BOE_035       = 3,
    EPASS_SCREEN_HSD_NV3052    = 4,
    EPASS_SCREEN_HG4274        = 5,
    EPASS_SCREEN_LCD10_SSD2828 = 6, /* 10" 800x1280 MIPI via SSD2828 bridge (B0.1) */
} epass_screen_type_t;

typedef struct {
    uint64_t magic;
    uint32_t version;
    uint32_t seq;
    uint32_t board_rev;
    uint32_t screen_type;
    uint32_t swap_br;
    uint32_t cpu_mhz;
    int32_t  brightness;
    uint32_t switch_interval;
    uint32_t switch_mode;
    uint32_t usb_mode;
    uint32_t ctrl_word;
    uint8_t  boot_slot;
    uint8_t  boot_style;       /* 0 = Clean Logo + 18f fade; 1 = srgnboot BIOS + progress + 18f fade */
    int8_t   tz_offset_hours;  /* Soft clock TZ offset (-12..+14, default +8) */
    uint8_t  ui_theme;         /* Next UI theme: 0 = Sable Ops, 1 = Lone Trail */
    uint8_t  onboarding_done;  /* 0 = launch quick_start tutorial on boot; 1 = completed/skipped */
    uint8_t  hw_configured;    /* 0 = factory universal boot (run HW/screen wizard); 1 = confirmed */
    uint8_t  reserved[10];
    uint32_t crc32;
} syscfg_data_t;

typedef struct {
    int (*read_slot)(void *ctx, int slot, void *buf, size_t len);
    int (*write_slot)(void *ctx, int slot, const void *buf, size_t len);
    void *ctx;
} syscfg_backend_t;

uint32_t syscfg_crc32(const void *data, size_t len);
void syscfg_defaults(syscfg_data_t *cfg);
int  syscfg_load(const syscfg_backend_t *be, syscfg_data_t *out_cfg);
int  syscfg_save(const syscfg_backend_t *be, syscfg_data_t *cfg);
const char *syscfg_board_rev_name(uint32_t rev);
const char *syscfg_screen_name(uint32_t screen);
