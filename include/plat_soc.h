#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "epass_fw_header.h"

#define PLAT_CAP_H264_VDEC   (1U << 0)
#define PLAT_CAP_H265_VDEC   (1U << 1)
#define PLAT_CAP_TOUCH       (1U << 2)
#define PLAT_CAP_AUDIO_CODEC (1U << 3)
#define PLAT_CAP_ESP32_BMC   (1U << 4)
#define PLAT_CAP_AB_OTA      (1U << 5)

typedef struct {
    uint32_t    soc_id;       /* EPASS_SOC_SUNIV_F1C200S / EPASS_SOC_SUNIV_F1C100S / EPASS_SOC_SUN20I_D1S */
    uint32_t    chip_ver_reg; /* Raw hardware version register (F1C: SRAM_VER_REG 0x01C00024) */
    uint32_t    dram_mib;     /* Probed DRAM size in MiB (32 or 64) */
    uint32_t    hw_caps;      /* Bitmask of PLAT_CAP_* */
    const char *soc_name;     /* "Allwinner F1C200s" / "Allwinner F1C100s" / "Allwinner D1s" */
    const char *arch_name;    /* "arm926ej-s" / "riscv64-c906" */
} plat_soc_info_t;

void plat_soc_init(void);
const plat_soc_info_t *plat_soc_get_info(void);
const epass_boot_handoff_t *plat_boot_handoff_get(void);
const char *plat_soc_name_from_id(uint32_t soc_id);
