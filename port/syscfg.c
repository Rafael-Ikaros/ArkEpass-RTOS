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

void syscfg_defaults(syscfg_data_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->magic = SYSCFG_MAGIC;
    cfg->version = SYSCFG_VERSION;
    cfg->seq = 0;
    cfg->board_rev = EPASS_BOARD_REV_0_6;
    cfg->screen_type = EPASS_SCREEN_LAOWU;
    cfg->swap_br = 1;
    cfg->cpu_mhz = 408;
    cfg->brightness = 6;
    cfg->switch_interval = 0;
    cfg->switch_mode = 0;
    cfg->usb_mode = 0;
    cfg->ctrl_word = 0;
    cfg->boot_slot = 0;
    cfg->boot_style = 0;       /* Default Style 0: Clean Logo + 18-frame fade */
    cfg->tz_offset_hours = 8;  /* Default UTC+8 */
    cfg->crc32 = syscfg_crc32(cfg, offsetof(syscfg_data_t, crc32));
}

static bool syscfg_is_valid(const syscfg_data_t *cfg)
{
    if (cfg->magic != SYSCFG_MAGIC || cfg->version != SYSCFG_VERSION) {
        return false;
    }
    uint32_t expect = syscfg_crc32(cfg, offsetof(syscfg_data_t, crc32));
    return cfg->crc32 == expect;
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
        return 0;
    }
    if (valid_a) {
        *out_cfg = slot_a;
        return 0;
    }
    if (valid_b) {
        *out_cfg = slot_b;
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
    cfg->magic = SYSCFG_MAGIC;
    cfg->version = SYSCFG_VERSION;
    cfg->seq++;
    cfg->crc32 = syscfg_crc32(cfg, offsetof(syscfg_data_t, crc32));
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

const char *syscfg_screen_name(uint32_t screen)
{
    switch (screen) {
    case EPASS_SCREEN_LAOWU:      return "laowu";
    case EPASS_SCREEN_HSD:        return "hsd";
    case EPASS_SCREEN_BOE:        return "boe";
    case EPASS_SCREEN_BOE_035:    return "boe_035";
    case EPASS_SCREEN_HSD_NV3052: return "hsd_nv3052";
    case EPASS_SCREEN_HG4274:        return "hg4274";
    case EPASS_SCREEN_LCD10_SSD2828: return "lcd10";
    default:                         return "unknown";
    }
}
