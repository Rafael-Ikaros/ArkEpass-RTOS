#include <ctype.h>
#include <stddef.h>
#include <string.h>
#include "syscfg.h"

uint32_t syscfg_crc32(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFUL;

    for (size_t i = 0; i < len; i++) {
        crc ^= p[i];
        for (int b = 0; b < 8; b++) {
            uint32_t mask = -(crc & 1U);
            crc = (crc >> 1) ^ (0xEDB88320UL & mask);
        }
    }
    return ~crc;
}

static uint32_t syscfg_wifi_ext_crc32(const syscfg_data_t *cfg)
{
    const uint8_t *base = (const uint8_t *)cfg + offsetof(syscfg_data_t, wifi_ext_magic);
    size_t len = offsetof(syscfg_data_t, wifi_ext_crc32) - offsetof(syscfg_data_t, wifi_ext_magic);
    return syscfg_crc32(base, len);
}

static bool syscfg_region_all_zero(const void *ptr, size_t len)
{
    const uint8_t *p = (const uint8_t *)ptr;
    for (size_t i = 0; i < len; i++) {
        if (p[i] != 0U) {
            return false;
        }
    }
    return true;
}

static bool syscfg_wifi_ext_all_zero(const syscfg_data_t *cfg)
{
    const uint8_t *p = (const uint8_t *)cfg + offsetof(syscfg_data_t, wifi_ext_magic);
    size_t len = SYSCFG_V1_WIFI_SIZE - offsetof(syscfg_data_t, wifi_ext_magic);
    return syscfg_region_all_zero(p, len);
}

static uint32_t syscfg_theme_ext_crc32(const syscfg_data_t *cfg)
{
    const uint8_t *base = (const uint8_t *)cfg + offsetof(syscfg_data_t, theme_ext_magic);
    size_t len = offsetof(syscfg_data_t, theme_ext_crc32) - offsetof(syscfg_data_t, theme_ext_magic);
    return syscfg_crc32(base, len);
}

static bool syscfg_theme_ext_all_zero(const syscfg_data_t *cfg)
{
    const uint8_t *p = (const uint8_t *)cfg + offsetof(syscfg_data_t, theme_ext_magic);
    size_t len = sizeof(syscfg_data_t) - offsetof(syscfg_data_t, theme_ext_magic);
    return syscfg_region_all_zero(p, len);
}

bool syscfg_is_valid_theme_id(const char *id)
{
    if (!id || id[0] == '\0') {
        return false;
    }
    size_t len = 0U;
    for (const char *p = id; *p != '\0'; p++) {
        unsigned char ch = (unsigned char)*p;
        bool ok = ((ch >= 'a' && ch <= 'z') ||
                   (ch >= '0' && ch <= '9') ||
                   ch == '_' || ch == '-');
        if (!ok) {
            return false;
        }
        len++;
        if (len > SYSCFG_THEME_ID_MAX) {
            return false;
        }
    }
    return len >= 1U;
}

static void syscfg_stamp_theme_ext(syscfg_data_t *cfg)
{
    cfg->theme_ext_magic = SYSCFG_THEME_EXT_MAGIC;
    cfg->active_theme_id[SYSCFG_THEME_ID_MAX] = '\0';
    if (!syscfg_is_valid_theme_id(cfg->active_theme_id)) {
        memset(cfg->active_theme_id, 0, sizeof(cfg->active_theme_id));
        memcpy(cfg->active_theme_id, "prts", 4U);
    } else {
        size_t len = strlen(cfg->active_theme_id);
        if (len < sizeof(cfg->active_theme_id)) {
            memset(cfg->active_theme_id + len, 0, sizeof(cfg->active_theme_id) - len);
        }
    }
    cfg->theme_ext_crc32 = syscfg_theme_ext_crc32(cfg);
}

void syscfg_set_active_theme(syscfg_data_t *cfg, const char *id)
{
    if (!cfg) {
        return;
    }
    memset(cfg->active_theme_id, 0, sizeof(cfg->active_theme_id));
    if (syscfg_is_valid_theme_id(id)) {
        size_t len = strlen(id);
        memcpy(cfg->active_theme_id, id, len);
        cfg->active_theme_id[len] = '\0';
    } else {
        memcpy(cfg->active_theme_id, "prts", 4U);
    }
    syscfg_stamp_theme_ext(cfg);
}

const char *syscfg_get_active_theme(const syscfg_data_t *cfg)
{
    if (cfg && syscfg_is_valid_theme_id(cfg->active_theme_id)) {
        return cfg->active_theme_id;
    }
    return "prts";
}

static void syscfg_stamp_wifi_ext(syscfg_data_t *cfg)
{
    cfg->wifi_ext_magic = SYSCFG_WIFI_EXT_MAGIC;
    cfg->wifi_auto_connect = (cfg->wifi_auto_connect && cfg->wifi_ssid[0] != '\0') ? 1U : 0U;
    memset(cfg->wifi_reserved, 0, sizeof(cfg->wifi_reserved));
    cfg->wifi_ssid[SYSCFG_WIFI_SSID_MAX] = '\0';
    cfg->wifi_pass[SYSCFG_WIFI_PASS_MAX] = '\0';
    memset(cfg->wifi_pad, 0, sizeof(cfg->wifi_pad));
    cfg->wifi_ext_crc32 = syscfg_wifi_ext_crc32(cfg);
}

void syscfg_defaults(syscfg_data_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->magic = SYSCFG_MAGIC;
    cfg->version = SYSCFG_VERSION;
    cfg->seq = 0;
    cfg->board_rev = EPASS_BOARD_REV_0_6;
    cfg->screen_type = EPASS_SCREEN_LAOWU;
    cfg->swap_br = syscfg_default_swap_br(cfg->screen_type);
    cfg->cpu_mhz = 408;
    cfg->brightness = 6;
    cfg->switch_interval = 0;
    cfg->switch_mode = 0;
    cfg->usb_mode = 5;         /* Default USB_SVC_MODE_EPASS */
    cfg->ctrl_word = 0;
    cfg->boot_slot = 0;
    cfg->boot_style = 0;       /* Default Style 0: Clean Logo + 18-frame fade */
    cfg->tz_offset_hours = 8;  /* Default UTC+8 */
    cfg->ui_theme = 1U;        /* Legacy PRTS hint */
    cfg->boot_app = EPASS_BOOT_APP_NONE;
    cfg->migration_flags = SYSCFG_MIG_B01_DEFAULT_EPM;
    cfg->key_lock_enabled = 0U;
    cfg->auto_lock_idx = 0U;
    cfg->unlock_hold_sec = 3U;
    cfg->crc32 = syscfg_crc32(cfg, offsetof(syscfg_data_t, crc32));
    syscfg_stamp_wifi_ext(cfg);
    syscfg_set_active_theme(cfg, "prts");
}

void syscfg_set_wifi(syscfg_data_t *cfg, const char *ssid, const char *pass, bool auto_connect)
{
    if (!cfg) {
        return;
    }
    memset(cfg->wifi_ssid, 0, sizeof(cfg->wifi_ssid));
    memset(cfg->wifi_pass, 0, sizeof(cfg->wifi_pass));
    if (ssid && ssid[0] != '\0') {
        size_t slen = strlen(ssid);
        if (slen > SYSCFG_WIFI_SSID_MAX) slen = SYSCFG_WIFI_SSID_MAX;
        memcpy(cfg->wifi_ssid, ssid, slen);
        cfg->wifi_ssid[slen] = '\0';
        if (pass && pass[0] != '\0') {
            size_t plen = strlen(pass);
            if (plen > SYSCFG_WIFI_PASS_MAX) plen = SYSCFG_WIFI_PASS_MAX;
            memcpy(cfg->wifi_pass, pass, plen);
            cfg->wifi_pass[plen] = '\0';
        }
        cfg->wifi_auto_connect = auto_connect ? 1U : 0U;
    } else {
        cfg->wifi_auto_connect = 0U;
    }
    syscfg_stamp_wifi_ext(cfg);
}

void syscfg_clear_wifi(syscfg_data_t *cfg)
{
    if (!cfg) {
        return;
    }
    memset(cfg->wifi_ssid, 0, sizeof(cfg->wifi_ssid));
    memset(cfg->wifi_pass, 0, sizeof(cfg->wifi_pass));
    cfg->wifi_auto_connect = 0U;
    syscfg_stamp_wifi_ext(cfg);
}

bool syscfg_has_wifi(const syscfg_data_t *cfg)
{
    return cfg && cfg->wifi_ssid[0] != '\0';
}

static bool syscfg_is_valid(const syscfg_data_t *cfg)
{
    if (cfg->magic != SYSCFG_MAGIC || cfg->version != SYSCFG_VERSION) {
        return false;
    }
    uint32_t expect = syscfg_crc32(cfg, offsetof(syscfg_data_t, crc32));
    if (cfg->crc32 != expect) {
        return false;
    }
    /* Accept legacy 72-byte records where Wi-Fi & theme tails are all zeros */
    if (syscfg_wifi_ext_all_zero(cfg)) {
        return syscfg_theme_ext_all_zero(cfg);
    }
    if (cfg->wifi_ext_magic != SYSCFG_WIFI_EXT_MAGIC ||
        cfg->wifi_ext_crc32 != syscfg_wifi_ext_crc32(cfg)) {
        return false;
    }
    /* Accept legacy 184-byte records where only the THM1 tail is all zeros */
    if (syscfg_theme_ext_all_zero(cfg)) {
        return true;
    }
    if (cfg->theme_ext_magic != SYSCFG_THEME_EXT_MAGIC) {
        return false;
    }
    return cfg->theme_ext_crc32 == syscfg_theme_ext_crc32(cfg);
}

static void syscfg_normalize_loaded(syscfg_data_t *cfg)
{
    uint32_t clean_scr = syscfg_sanitize_screen(cfg->screen_type);
    if (clean_scr != cfg->screen_type) {
        cfg->screen_type = clean_scr;
        cfg->swap_br = syscfg_default_swap_br(clean_scr);
    }
    syscfg_stamp_wifi_ext(cfg);
    if (syscfg_theme_ext_all_zero(cfg) || cfg->theme_ext_magic != SYSCFG_THEME_EXT_MAGIC) {
        syscfg_set_active_theme(cfg, "prts");
    } else {
        syscfg_stamp_theme_ext(cfg);
    }
}

int syscfg_load(const syscfg_backend_t *be, syscfg_data_t *out_cfg)
{
    syscfg_data_t slot_a;
    syscfg_data_t slot_b;
    bool valid_a = false;
    bool valid_b = false;

    if (!out_cfg) {
        return -1;
    }
    memset(&slot_a, 0, sizeof(slot_a));
    memset(&slot_b, 0, sizeof(slot_b));
    if (be && be->read_slot) {
        if (be->read_slot(be->ctx, 0, &slot_a, sizeof(slot_a)) == 0) {
            valid_a = syscfg_is_valid(&slot_a);
        }
        if (be->read_slot(be->ctx, 1, &slot_b, sizeof(slot_b)) == 0) {
            valid_b = syscfg_is_valid(&slot_b);
        }
    }

    if (valid_a && valid_b) {
        *out_cfg = ((int32_t)(slot_a.seq - slot_b.seq) >= 0) ? slot_a : slot_b;
        syscfg_normalize_loaded(out_cfg);
        return 0;
    }
    if (valid_a) {
        *out_cfg = slot_a;
        syscfg_normalize_loaded(out_cfg);
        return 0;
    }
    if (valid_b) {
        *out_cfg = slot_b;
        syscfg_normalize_loaded(out_cfg);
        return 0;
    }

    syscfg_defaults(out_cfg);
    return 1; /* Defaults loaded (no valid flash record yet) */
}

int syscfg_save(const syscfg_backend_t *be, syscfg_data_t *cfg)
{
    int target_slot;

    if (!be || !be->write_slot || !cfg) {
        return -1;
    }
    cfg->screen_type = syscfg_sanitize_screen(cfg->screen_type);
    cfg->magic = SYSCFG_MAGIC;
    cfg->version = SYSCFG_VERSION;
    cfg->seq++;
    cfg->crc32 = syscfg_crc32(cfg, offsetof(syscfg_data_t, crc32));
    syscfg_stamp_wifi_ext(cfg);
    syscfg_stamp_theme_ext(cfg);
    target_slot = (int)(cfg->seq & 1U);
    return be->write_slot(be->ctx, target_slot, cfg, sizeof(*cfg));
}

const char *syscfg_board_rev_name(uint32_t rev)
{
    switch (rev) {
    case EPASS_BOARD_REV_0_2: return "0.2";
    case EPASS_BOARD_REV_0_3: return "0.3";
    case EPASS_BOARD_REV_0_5: return "0.5";
    case EPASS_BOARD_REV_0_6:  return "0.6";
    case EPASS_BOARD_REV_B0_1: return "b0.1";
    default:                   return "unknown";
    }
}

uint32_t syscfg_sanitize_screen(uint32_t screen)
{
    switch (screen) {
    case EPASS_SCREEN_LAOWU:
    case EPASS_SCREEN_HSD:
    case EPASS_SCREEN_BOE:
    case EPASS_SCREEN_HG4274:
    case EPASS_SCREEN_LCD10_SSD2828:
        return screen;
    case 3U: /* Legacy EPASS_SCREEN_BOE_035 -> BOE */
        return EPASS_SCREEN_BOE;
    case 4U: /* Legacy EPASS_SCREEN_HSD_NV3052 -> HSD */
        return EPASS_SCREEN_HSD;
    default:
        return EPASS_SCREEN_LAOWU;
    }
}

const char *syscfg_screen_name(uint32_t screen)
{
    switch (syscfg_sanitize_screen(screen)) {
    case EPASS_SCREEN_LAOWU:         return "laowu";
    case EPASS_SCREEN_HSD:           return "hsd";
    case EPASS_SCREEN_BOE:           return "boe";
    case EPASS_SCREEN_HG4274:        return "hg4274";
    case EPASS_SCREEN_LCD10_SSD2828: return "lcd10";
    default:                         return "laowu";
    }
}

uint32_t syscfg_default_swap_br(uint32_t screen)
{
    switch (syscfg_sanitize_screen(screen)) {
    case EPASS_SCREEN_LAOWU:
    case EPASS_SCREEN_LCD10_SSD2828:
        return 1U;
    case EPASS_SCREEN_HSD:
    case EPASS_SCREEN_BOE:
    case EPASS_SCREEN_HG4274:
    default:
        return 0U;
    }
}

static bool syscfg_streq_ci(const char *a, const char *b)
{
    if (!a || !b) return false;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }
    return (*a == '\0' && *b == '\0');
}

const char *syscfg_boot_app_name(uint8_t boot_app)
{
    switch (boot_app) {
    case EPASS_BOOT_APP_BAMBU_PANEL: return "bambu_panel";
    case EPASS_BOOT_APP_USB_CAST:    return "usb_cast";
    case EPASS_BOOT_APP_NONE:
    default:                         return "none";
    }
}

bool syscfg_parse_boot_app(const char *str, uint8_t *out_boot_app)
{
    if (!str || !str[0] || !out_boot_app) {
        return false;
    }
    if (syscfg_streq_ci(str, "none") || syscfg_streq_ci(str, "menu") ||
        syscfg_streq_ci(str, "off") || strcmp(str, "0") == 0) {
        *out_boot_app = EPASS_BOOT_APP_NONE;
        return true;
    }
    if (syscfg_streq_ci(str, "bambu_panel") || syscfg_streq_ci(str, "bambu") ||
        strcmp(str, "1") == 0) {
        *out_boot_app = EPASS_BOOT_APP_BAMBU_PANEL;
        return true;
    }
    if (syscfg_streq_ci(str, "usb_cast") || syscfg_streq_ci(str, "cast") ||
        strcmp(str, "2") == 0) {
        *out_boot_app = EPASS_BOOT_APP_USB_CAST;
        return true;
    }
    return false;
}

bool syscfg_migrate_b01_default_epm(syscfg_data_t *cfg)
{
    if (!cfg || cfg->board_rev != EPASS_BOARD_REV_B0_1) {
        return false;
    }
    if ((cfg->migration_flags & SYSCFG_MIG_B01_DEFAULT_EPM) != 0U) {
        return false;
    }
    cfg->migration_flags |= SYSCFG_MIG_B01_DEFAULT_EPM;
    if (cfg->usb_mode == 2U) { /* Legacy USB_SVC_MODE_RNDIS -> USB_SVC_MODE_EPASS */
        cfg->usb_mode = 5U;
    }
    return true;
}

void syscfg_theme_splash_colors(uint8_t ui_theme, uint16_t *out_bg, uint16_t *out_accent,
                                uint16_t *out_text, const char **out_tag)
{
    (void)ui_theme;
    /* Built-in default theme palette: PRTS (曜石黑 + 战术青 + 冷白字).
     * External theme packs override splash colors via 1:/themes/<id>/theme.json. */
    uint16_t bg     = (uint16_t)(((0x0AU >> 3) << 11) | ((0x0DU >> 2) << 5) | (0x13U >> 3));
    uint16_t accent = (uint16_t)(((0x23U >> 3) << 11) | ((0xADU >> 2) << 5) | (0xE5U >> 3));
    uint16_t text   = (uint16_t)(((0xE8U >> 3) << 11) | ((0xEEU >> 2) << 5) | (0xF6U >> 3));
    const char *tag = "PRTS // TERMINAL";
    if (out_bg)     *out_bg = bg;
    if (out_accent) *out_accent = accent;
    if (out_text)   *out_text = text;
    if (out_tag)    *out_tag = tag;
}
