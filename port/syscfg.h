#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SYSCFG_MAGIC            0x3147464353415045ULL /* "EPASCFG1" */
#define SYSCFG_VERSION          1U
#define SYSCFG_WIFI_EXT_MAGIC   0x31464957UL /* "WIF1" */
#define SYSCFG_WIFI_SSID_MAX    32U
#define SYSCFG_WIFI_PASS_MAX    64U
#define SYSCFG_THEME_EXT_MAGIC  0x314D4854UL /* "THM1" LE */
#define SYSCFG_THEME_ID_MAX     23U
#define SYSCFG_MIG_B01_DEFAULT_EPM (1U << 0) /* Legacy B0.1 usb_mode=2 -> 5 (EPM) one-time migration */
#define SYSCFG_MIG_V150_CEREMONY   (1U << 1) /* v1.5.0 one-time startup ceremony for OTA upgraders */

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
    /* Legacy 3 (boe_035) -> EPASS_SCREEN_BOE, 4 (hsd_nv3052) -> EPASS_SCREEN_HSD */
    EPASS_SCREEN_HG4274        = 5,
    EPASS_SCREEN_LCD10_SSD2828 = 6, /* 10" 800x1280 MIPI via SSD2828 bridge (B0.1) */
} epass_screen_type_t;

typedef enum {
    EPASS_BOOT_APP_NONE        = 0, /* Boot into normal UI / main menu */
    EPASS_BOOT_APP_BAMBU_PANEL = 1, /* Auto-launch bambu_panel (拓竹副屏) */
    EPASS_BOOT_APP_USB_CAST    = 2, /* Auto-launch usb_cast (USB 副屏投屏) */
} epass_boot_app_t;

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
    uint8_t  ui_theme;         /* Next UI theme: 0=rhine, 1=prts, 2=endfield, 3=starrail, 4=zzz, 5=genshin */
    uint8_t  onboarding_done;  /* 0 = launch quick_start tutorial on boot; 1 = completed/skipped */
    uint8_t  hw_configured;    /* 0 = factory universal boot (run HW/screen wizard); 1 = confirmed */
    uint8_t  boot_app;         /* 0 = none (menu), 1 = bambu_panel, 2 = usb_cast */
    uint8_t  migration_flags;  /* Bitmask of completed one-time config migrations (SYSCFG_MIG_*) */
    uint8_t  key_lock_enabled; /* 0 = off (default), 1 = on (main screen key lock) */
    uint8_t  auto_lock_idx;    /* 0=10s, 1=30s, 2=1m, 3=3m, 4=5m */
    uint8_t  unlock_hold_sec;  /* 0 or 3 = default 3s; 1..5 = 1..5s hold to unlock */
    uint8_t  first_boot_anim_done; /* 0 = pending one-shot startup ceremony after FEL + QuickStart; 1 = played */
    uint8_t  reserved[4];
    uint32_t crc32;

    /* Appended v1.1 Wi-Fi auto-connect extension (offset 72..183, independent CRC32 so
     * legacy 72-byte epass_cfg_a/b.bin files and older bootloaders stay 100% compatible). */
    uint32_t wifi_ext_magic;    /* SYSCFG_WIFI_EXT_MAGIC when present */
    uint8_t  wifi_auto_connect; /* 1 = auto-join saved SSID at boot */
    uint8_t  wifi_reserved[3];
    char     wifi_ssid[SYSCFG_WIFI_SSID_MAX + 1U];
    char     wifi_pass[SYSCFG_WIFI_PASS_MAX + 1U];
    uint8_t  wifi_pad[2];
    uint32_t wifi_ext_crc32;    /* CRC32 of [wifi_ext_magic .. wifi_pad] */

    /* Appended v1.5 Theme ID extension (offset 184..215, independent CRC32 so
     * legacy 72-byte and 184-byte epass_cfg_a/b.bin files stay 100% compatible). */
    uint32_t theme_ext_magic;   /* SYSCFG_THEME_EXT_MAGIC when present */
    char     active_theme_id[SYSCFG_THEME_ID_MAX + 1U]; /* 24 bytes: "" or "prts" = built-in PRTS */
    uint32_t theme_ext_crc32;   /* CRC32 of [theme_ext_magic .. active_theme_id] */
} syscfg_data_t;

#define SYSCFG_V1_BASE_SIZE     (offsetof(syscfg_data_t, crc32) + sizeof(uint32_t))
#define SYSCFG_V1_WIFI_SIZE     (offsetof(syscfg_data_t, wifi_ext_crc32) + sizeof(uint32_t))

typedef struct {
    int (*read_slot)(void *ctx, int slot, void *buf, size_t len);
    int (*write_slot)(void *ctx, int slot, const void *buf, size_t len);
    void *ctx;
} syscfg_backend_t;

uint32_t syscfg_crc32(const void *data, size_t len);
void syscfg_defaults(syscfg_data_t *cfg);
int  syscfg_load(const syscfg_backend_t *be, syscfg_data_t *out_cfg);
int  syscfg_save(const syscfg_backend_t *be, syscfg_data_t *cfg);
void syscfg_set_wifi(syscfg_data_t *cfg, const char *ssid, const char *pass, bool auto_connect);
void syscfg_clear_wifi(syscfg_data_t *cfg);
bool syscfg_has_wifi(const syscfg_data_t *cfg);
const char *syscfg_board_rev_name(uint32_t rev);
const char *syscfg_screen_name(uint32_t screen);
uint32_t    syscfg_sanitize_screen(uint32_t screen);
uint32_t    syscfg_default_swap_br(uint32_t screen);
const char *syscfg_boot_app_name(uint8_t boot_app);
bool syscfg_parse_boot_app(const char *str, uint8_t *out_boot_app);
bool syscfg_migrate_b01_default_epm(syscfg_data_t *cfg);
bool syscfg_is_valid_theme_id(const char *id);
void syscfg_set_active_theme(syscfg_data_t *cfg, const char *id);
const char *syscfg_get_active_theme(const syscfg_data_t *cfg);
void syscfg_theme_splash_colors(uint8_t ui_theme, uint16_t *out_bg, uint16_t *out_accent,
                                uint16_t *out_text, const char **out_tag);
