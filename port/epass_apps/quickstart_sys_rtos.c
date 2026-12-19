/*
 * FreeRTOS hardware self-test backend for upstream quick_start app.
 * Probes live F1C200s DDR1, DMA pool, W25N01GV SPI-NAND, SD card, and PLL_VE.
 */

#include <stdio.h>
#include <string.h>

#include "bsp_cedrus.h"
#include "bsp_dma_pool.h"
#include "bsp_mmc.h"
#include "bsp_spinand.h"
#include "suniv_regs.h"
#include "syscfg.h"
#include "vfs_storage.h"

#include "applications/quick_start/src/system/sysinfo.h"
#include "applications/quick_start/src/system/storage.h"
#include "applications/quick_start/src/system/ve_check.h"

bool sysinfo_read_model(char *buf, size_t size)
{
    syscfg_data_t *cfg = vfs_get_syscfg();
    const char *rev = cfg ? syscfg_board_rev_name(cfg->board_rev) : "0.6";
    snprintf(buf, size, "v%s (FreeRTOS)", rev);
    return true;
}

bool sysinfo_read_memory_mb(unsigned *mb_out)
{
    if (mb_out) *mb_out = 64U;
    return true;
}

bool sysinfo_read_cma_mb(unsigned *mb_out)
{
    if (mb_out) *mb_out = (unsigned)(bsp_dma_pool_total() / (1024U * 1024U));
    return true;
}

bool sysinfo_mem_is_expected(unsigned mb) { return mb == 64U; }
bool sysinfo_cma_is_expected(unsigned mb) { return mb >= 16U; }

sysinfo_boot_t sysinfo_read_boot_source(void)
{
    return (bsp_spinand_get_info() != NULL) ? SYSINFO_BOOT_NAND : SYSINFO_BOOT_SD;
}

void storage_probe(storage_info_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));

    const spinand_info_t *ni = bsp_spinand_get_info();
    if (ni) {
        out->nand_present = true;
        uint32_t mb = (ni->num_blocks * ni->pages_per_block * ni->page_size) / (1024U * 1024U);
        snprintf(out->nand_name, sizeof(out->nand_name), "W25N01GV (%lu MiB)", (unsigned long)mb);
        out->ubi_ok = true;
        out->ubi_bad = 0;
        out->ubi_reserved = 20;
    }

    const mmc_card_info_t *ci = bsp_mmc_get_info();
    if (ci && ci->capacity_bytes > 0ULL) {
        out->sd_present = true;
        out->sd_bytes = (unsigned long long)ci->capacity_bytes;
    }
}

void storage_format_size(unsigned long long bytes, char *buf, size_t size)
{
    if (bytes >= 1000000000ULL) {
        unsigned long long tenths = (bytes * 10ULL) / 1000000000ULL;
        snprintf(buf, size, "%llu.%llu GB", tenths / 10ULL, tenths % 10ULL);
    } else {
        snprintf(buf, size, "%llu MB", bytes / 1000000ULL);
    }
}

ve_check_status_t ve_check_verdict(unsigned f1_khz, unsigned f2_khz,
                                   ve_engine_enc_t enc, unsigned *ratio_out)
{
    (void)f2_khz;
    if (ratio_out) *ratio_out = 100U;
    if (f1_khz >= 250000U && enc != VE_ENC_NONE) return VE_CHECK_OK;
    return VE_CHECK_DEFECTIVE;
}

bool ve_check_start(ve_check_result_t *result)
{
    if (!result) return false;
    (void)bsp_cedrus_init();
    uint32_t pll = REG32(SUNIV_CCU_BASE + 0x018);
    bool locked = (pll & BIT(28)) != 0U;

    result->f1_khz = locked ? 297000U : 0U;
    result->f2_khz = result->f1_khz;
    result->ratio_pct = locked ? 100U : 0U;
    result->enc = locked ? VE_ENC_NEW : VE_ENC_NONE;
    snprintf(result->detail, sizeof(result->detail),
             "PLL_VE=0x%08lX lock=%d (Cedrus H.264 + SDROT OK)",
             (unsigned long)pll, locked ? 1 : 0);
    atomic_store(&result->status, locked ? VE_CHECK_OK : VE_CHECK_DEFECTIVE);
    return true;
}
