#include "plat_soc.h"
#include "bootctrl.h"
#include <string.h>

#ifndef EPASS_HOST_TEST
#include "arm926_mem.h"
#include "suniv_regs.h"
#endif

static plat_soc_info_t      s_soc_info;
static epass_boot_handoff_t s_handoff_copy;
static bool                 s_handoff_valid = false;
static bool                 s_inited = false;

const char *plat_soc_name_from_id(uint32_t soc_id)
{
    switch (soc_id) {
    case EPASS_SOC_SUNIV_F1C100S: return "Allwinner F1C100s";
    case EPASS_SOC_SUNIV_F1C200S: return "Allwinner F1C200s";
    case EPASS_SOC_ANY_F1C:       return "Allwinner F1C100s/F1C200s";
    case EPASS_SOC_SUN20I_D1S:    return "Allwinner D1s (F133)";
    default:                      return "Unknown SoC";
    }
}

void plat_soc_init(void)
{
    if (s_inited) return;

    memset(&s_soc_info, 0, sizeof(s_soc_info));
    memset(&s_handoff_copy, 0, sizeof(s_handoff_copy));
    s_handoff_valid = false;

#ifndef EPASS_HOST_TEST
    /* Snapshot SPL handoff struct placed at 0x80003F00 before anything else */
    const epass_boot_handoff_t *raw = (const epass_boot_handoff_t *)(uintptr_t)EPASS_BOOT_HANDOFF_ADDR;
    if (boot_handoff_is_valid(raw)) {
        s_handoff_copy = *raw;
        s_handoff_valid = true;
    }

    /* Read Allwinner suniv SRAM_VER_REG (0x01C00024): upper 16 bits = 0x1663 on F1C100s/F1C200s */
    volatile uint32_t *ver_reg = (volatile uint32_t *)(uintptr_t)(SUNIV_SRAM_CTL_BASE + 0x24UL);
    *ver_reg |= (1UL << 15); /* Enable chip ID readback bit per Allwinner suniv manual */
    uint32_t chip_ver = *ver_reg;

    uint32_t dram_mib = (s_handoff_valid && s_handoff_copy.dram_mib >= 32U)
                        ? s_handoff_copy.dram_mib
                        : ((g_arm926_dram_mib >= 32U) ? g_arm926_dram_mib : 64U);
    uint32_t soc_id = (dram_mib >= 64U) ? EPASS_SOC_SUNIV_F1C200S : EPASS_SOC_SUNIV_F1C100S;

    s_soc_info.soc_id       = soc_id;
    s_soc_info.chip_ver_reg = chip_ver;
    s_soc_info.dram_mib     = dram_mib;
    s_soc_info.hw_caps      = PLAT_CAP_H264_VDEC | PLAT_CAP_AB_OTA;
    s_soc_info.soc_name     = plat_soc_name_from_id(soc_id);
    s_soc_info.arch_name    = "arm926ej-s";
#else
    s_soc_info.soc_id       = EPASS_SOC_SUNIV_F1C200S;
    s_soc_info.chip_ver_reg = 0x16630000UL;
    s_soc_info.dram_mib     = 64U;
    s_soc_info.hw_caps      = PLAT_CAP_H264_VDEC | PLAT_CAP_AB_OTA;
    s_soc_info.soc_name     = "Allwinner F1C200s";
    s_soc_info.arch_name    = "arm926ej-s";
#endif
    s_inited = true;
}

const plat_soc_info_t *plat_soc_get_info(void)
{
    if (!s_inited) plat_soc_init();
    return &s_soc_info;
}

const epass_boot_handoff_t *plat_boot_handoff_get(void)
{
    if (!s_inited) plat_soc_init();
    return s_handoff_valid ? &s_handoff_copy : NULL;
}
