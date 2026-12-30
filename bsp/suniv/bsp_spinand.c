#include <string.h>
#include "bsp_spinand.h"
#include "bsp_spi.h"
#include "bsp_timer.h"
#if !defined(EPASS_SPL_BUILD) && !defined(EPASS_HOST_TEST)
#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"
#endif

#define CMD_RESET               0xFFU
#define CMD_GET_FEATURE         0x0FU
#define CMD_SET_FEATURE         0x1FU
#define CMD_READ_ID             0x9FU
#define CMD_PAGE_READ           0x13U
#define CMD_READ_FROM_CACHE     0x03U
#define CMD_READ_FROM_CACHE_X2  0x3BU
#define CMD_WRITE_ENABLE        0x06U
#define CMD_PROGRAM_LOAD        0x02U
#define CMD_PROGRAM_LOAD_RAND   0x84U
#define CMD_PROGRAM_EXEC        0x10U
#define CMD_BLOCK_ERASE         0xD8U
#define CMD_DIE_SELECT          0xC2U

#define REG_PROTECTION          0xA0U
#define REG_CONFIG              0xB0U
#define REG_STATUS              0xC0U

#define CFG_OTP_ENABLE          0x40U
#define CFG_ECC_ENABLE          0x10U
#define CFG_WINBOND_BUF_READ    0x08U

#define STATUS_OIP              0x01U
#define STATUS_E_FAIL           0x04U
#define STATUS_P_FAIL           0x08U
#define STATUS_ECC_MASK         0x30U
#define STATUS_ECC_OK           0x00U
#define STATUS_ECC_CORR         0x10U
#define STATUS_ECC_UNCOR        0x20U

static spinand_info_t s_info;
static spinand_stats_t s_stats;
static bool s_present = false;
static bool s_read_only = true;
static uint32_t s_active_die = 0xFFFFFFFFUL;
static int s_bad_block_count_cache = -1;
#if !defined(EPASS_SPL_BUILD)
static uint8_t s_uid[16];
static bool    s_uid_valid = false;
#endif

static void spinand_record_err(uint32_t op, uint32_t page, int rc, uint8_t st)
{
    s_stats.last_err_op = op;
    s_stats.last_err_page = page;
    s_stats.last_err_rc = rc;
    s_stats.last_err_st = st;
    if (rc == -3) {
        s_stats.err_wait_tmo++;
    } else if (rc == -5) {
        s_stats.err_ecc_uncor++;
    } else if (rc == -6) {
        s_stats.err_erase_fail++;
    } else if (rc == -7) {
        s_stats.err_prog_fail++;
    } else if (rc < 0) {
        s_stats.err_spi_xfer++;
    }
}
#if !defined(EPASS_SPL_BUILD) && !defined(EPASS_HOST_TEST)
static SemaphoreHandle_t s_spinand_mtx = NULL;

static void spinand_lock(void)
{
    if (xTaskGetSchedulerState() != taskSCHEDULER_RUNNING) {
        return;
    }
    if (s_spinand_mtx == NULL) {
        taskENTER_CRITICAL();
        if (s_spinand_mtx == NULL) {
            s_spinand_mtx = xSemaphoreCreateMutex();
        }
        taskEXIT_CRITICAL();
    }
    if (s_spinand_mtx != NULL) {
        (void)xSemaphoreTake(s_spinand_mtx, portMAX_DELAY);
    }
}

static void spinand_unlock(void)
{
    if (s_spinand_mtx != NULL && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
        (void)xSemaphoreGive(s_spinand_mtx);
    }
}
#else
static inline void spinand_lock(void) {}
static inline void spinand_unlock(void) {}
#endif

static int spinand_select_die_for_page(uint32_t page)
{
    if (!s_info.has_die_select) {
        return 0;
    }
    uint32_t block = page / s_info.pages_per_block;
    uint32_t die = block / s_info.blocks_per_die;
    if (die == s_active_die) {
        return 0;
    }
    uint8_t cmd[2] = { CMD_DIE_SELECT, (uint8_t)die };
    int rc = bsp_spi0_cmd_write(cmd, 2, NULL, 0);
    if (rc == 0) {
        s_active_die = die;
    }
    return rc;
}

static int spinand_get_feature(uint8_t reg, uint8_t *val)
{
    uint8_t cmd[2] = { CMD_GET_FEATURE, reg };
    return bsp_spi0_cmd_read(cmd, 2, val, 1);
}

static int spinand_set_feature(uint8_t reg, uint8_t val)
{
    uint8_t cmd[3] = { CMD_SET_FEATURE, reg, val };
    return bsp_spi0_cmd_write(cmd, 3, NULL, 0);
}

static int spinand_wait_ready(uint8_t *out_status, uint32_t timeout_us)
{
    uint64_t deadline = bsp_timer_get_us64() + timeout_us;
    uint8_t st = 0;

    for (;;) {
        int rc = spinand_get_feature(REG_STATUS, &st);
        if (rc != 0) {
            return rc;
        }
        if (!(st & STATUS_OIP)) {
            if (out_status) {
                *out_status = st;
            }
            return 0;
        }
        if (bsp_timer_get_us64() > deadline) {
            /* Re-read REG_STATUS once after deadline: if this task was preempted
             * by another FreeRTOS thread while OIP cleared, do not misreport timeout. */
            rc = spinand_get_feature(REG_STATUS, &st);
            if (rc != 0) {
                return rc;
            }
            if (!(st & STATUS_OIP)) {
                s_stats.wait_late_ok++;
                if (out_status) {
                    *out_status = st;
                }
                return 0;
            }
            if (out_status) {
                *out_status = st;
            }
            return -3;
        }
    }
}

static int spinand_write_enable(void)
{
    uint8_t cmd = CMD_WRITE_ENABLE;
    return bsp_spi0_cmd_write(&cmd, 1, NULL, 0);
}

static uint32_t die_local_page(uint32_t page)
{
    if (!s_info.has_die_select) {
        return page;
    }
    uint32_t pages_per_die = s_info.blocks_per_die * s_info.pages_per_block;
    return page % pages_per_die;
}

static void spinand_unlock_and_config(void)
{
    uint8_t cfg = 0;
    uint32_t dies = s_info.has_die_select ? 2U : 1U;
    for (uint32_t d = 0; d < dies; d++) {
        if (s_info.has_die_select) {
            spinand_select_die_for_page(d * s_info.blocks_per_die * s_info.pages_per_block);
        }
        if (spinand_get_feature(REG_CONFIG, &cfg) == 0) {
            cfg |= CFG_ECC_ENABLE;
            if (!s_info.is_macronix) {
                cfg |= CFG_WINBOND_BUF_READ;
            }
            spinand_set_feature(REG_CONFIG, cfg);
        }
        spinand_set_feature(REG_PROTECTION, 0x00U);
    }
}

#if !defined(EPASS_SPL_BUILD)
/* Read factory-programmed 16-byte Unique ID from OTP Page 0x00 (Winbond W25N/W25M
 * and compatible SPI-NAND parts store 16B UID followed by 16B bitwise complement).
 * Always restores REG_CONFIG before returning so normal array reads are never affected. */
static void spinand_probe_unique_id(void)
{
    uint8_t orig_cfg = 0;
    uint8_t raw[32];
    uint8_t page_cmd[4] = { CMD_PAGE_READ, 0x00U, 0x00U, 0x00U };
    uint8_t cache_cmd[4] = { CMD_READ_FROM_CACHE, 0x00U, 0x00U, 0x00U };

    s_uid_valid = false;
    memset(s_uid, 0, sizeof(s_uid));

    if (s_info.has_die_select && spinand_select_die_for_page(0U) != 0) {
        return;
    }
    if (spinand_get_feature(REG_CONFIG, &orig_cfg) != 0) {
        return;
    }

    uint8_t otp_cfg = (uint8_t)((orig_cfg | CFG_OTP_ENABLE) & (uint8_t)~CFG_ECC_ENABLE);
    if (!s_info.is_macronix) {
        otp_cfg |= CFG_WINBOND_BUF_READ;
    }
    if (spinand_set_feature(REG_CONFIG, otp_cfg) != 0) {
        return;
    }

    memset(raw, 0, sizeof(raw));
    int rc = bsp_spi0_cmd_write(page_cmd, 4, NULL, 0);
    if (rc == 0) {
        rc = spinand_wait_ready(NULL, 50000U);
    }
    if (rc == 0) {
        rc = bsp_spi0_cmd_read(cache_cmd, 4, raw, sizeof(raw));
    }

    /* Unconditionally restore REG_CONFIG (clears OTP-E back to normal array mode) */
    (void)spinand_set_feature(REG_CONFIG, orig_cfg);

    if (rc != 0) {
        return;
    }

    bool all_zero = true;
    bool all_ff = true;
    for (int i = 0; i < 16; i++) {
        if ((uint8_t)(raw[i] ^ raw[16 + i]) != 0xFFU) {
            return;
        }
        if (raw[i] != 0x00U) all_zero = false;
        if (raw[i] != 0xFFU) all_ff = false;
    }
    if (all_zero || all_ff) {
        return;
    }

    memcpy(s_uid, raw, sizeof(s_uid));
    s_uid_valid = true;
}
#endif

int bsp_spinand_init(bool read_only)
{
    uint8_t rst = CMD_RESET;
    uint8_t id_cmd[2] = { CMD_READ_ID, 0x00U };
    uint8_t id[4] = {0};
    int rc = -4;

    s_present = false;
    s_read_only = read_only;
    s_active_die = 0xFFFFFFFFUL;
    memset(&s_info, 0, sizeof(s_info));
    memset(&s_stats, 0, sizeof(s_stats));

    /* Probe at 20 MHz (eff_hz <= 24 MHz -> SDM=1 rising-edge sample) for wide timing margin,
     * with 3-attempt retry so warm SPL->RTOS handoff never trips on a busy or glitching bus. */
    for (int attempt = 0; attempt < 3; attempt++) {
        bsp_spi0_init(20000000UL);
        (void)spinand_wait_ready(NULL, 20000U);

        rc = bsp_spi0_cmd_write(&rst, 1, NULL, 0);
        if (rc == 0) {
            bsp_udelay(2500);
            (void)spinand_wait_ready(NULL, 50000U);
            memset(id, 0, sizeof(id));
            rc = bsp_spi0_cmd_read(id_cmd, 2, id, 4);
            if (rc == 0 && id[0] != 0xFFU && id[0] != 0x00U) {
                break;
            }
            if (rc == 0) {
                rc = -4;
            }
        }
        bsp_udelay(5000);
    }
    if (rc != 0) {
        return rc;
    }

    memcpy(s_info.id, id, 4);
    if (id[0] == 0xEFU && id[1] == 0xAAU && id[2] == 0x21U) {
        s_info.id_len = 3;
        s_info.name = "Winbond W25N01GV (128 MiB)";
        s_info.page_size = 2048U;
        s_info.oob_size = 64U;
        s_info.pages_per_block = 64U;
        s_info.num_blocks = 1024U;
        s_info.blocks_per_die = 1024U;
    } else if (id[0] == 0xEFU && id[1] == 0xAEU && id[2] == 0x21U) {
        s_info.id_len = 3;
        s_info.name = "Winbond W25N01KV (128 MiB)";
        s_info.page_size = 2048U;
        s_info.oob_size = 64U;
        s_info.pages_per_block = 64U;
        s_info.num_blocks = 1024U;
        s_info.blocks_per_die = 1024U;
    } else if (id[0] == 0xEFU && id[1] == 0xAAU && id[2] == 0x22U) {
        s_info.id_len = 3;
        s_info.name = "Winbond W25N02KV (256 MiB)";
        s_info.page_size = 2048U;
        s_info.oob_size = 128U;
        s_info.pages_per_block = 64U;
        s_info.num_blocks = 2048U;
        s_info.blocks_per_die = 2048U;
    } else if (id[0] == 0xEFU && id[1] == 0xABU && id[2] == 0x21U) {
        s_info.id_len = 3;
        s_info.name = "Winbond W25M02GV (256 MiB dual-die)";
        s_info.page_size = 2048U;
        s_info.oob_size = 64U;
        s_info.pages_per_block = 64U;
        s_info.num_blocks = 2048U;
        s_info.blocks_per_die = 1024U;
        s_info.has_die_select = true;
    } else if (id[0] == 0xC2U && id[1] == 0x12U) {
        s_info.id_len = 2;
        s_info.name = "Macronix MX35LF1GE4AB (128 MiB)";
        s_info.page_size = 2048U;
        s_info.oob_size = 64U;
        s_info.pages_per_block = 64U;
        s_info.num_blocks = 1024U;
        s_info.blocks_per_die = 1024U;
        s_info.is_macronix = true;
    } else if (id[0] == 0xC2U && id[1] == 0x22U) {
        s_info.id_len = 2;
        s_info.name = "Macronix MX35LF2GE4AB (256 MiB)";
        s_info.page_size = 2048U;
        s_info.oob_size = 64U;
        s_info.pages_per_block = 64U;
        s_info.num_blocks = 2048U;
        s_info.blocks_per_die = 2048U;
        s_info.is_macronix = true;
    } else if (id[0] == 0xFFU || id[0] == 0x00U) {
        return -4;
    } else {
        /* Conservative 128 MiB 2K+64 fallback for compatible SPI-NAND */
        s_info.id_len = 3;
        s_info.name = "Generic SPI-NAND (assumed 128 MiB)";
        s_info.page_size = 2048U;
        s_info.oob_size = 64U;
        s_info.pages_per_block = 64U;
        s_info.num_blocks = 1024U;
        s_info.blocks_per_die = 1024U;
    }

    s_present = true;

#if !defined(EPASS_SPL_BUILD)
    /* Probe OTP Unique ID while SPI0 is still at the conservative 20 MHz probe clock */
    spinand_probe_unique_id();
#endif

    /* Raise SPI0 bus clock to 50 MHz (AHB 200 / 4, mid-window zero-adjustment) after ID probe */
    bsp_spi0_set_speed(50000000UL);
    s_stats.spi_hz = 50000000UL;

    /* Ensure on-die ECC is enabled; keep BUF=1 for Winbond standard cache read */
    if (!read_only) {
        spinand_unlock_and_config();
    }

    return 0;
}

bool bsp_spinand_is_present(void)
{
    return s_present;
}

bool bsp_spinand_is_read_only(void)
{
    return s_read_only;
}

void bsp_spinand_set_read_only(bool ro)
{
    s_read_only = ro;
    if (!ro && s_present) {
        spinand_lock();
        spinand_unlock_and_config();
        spinand_unlock();
    }
}

void bsp_spinand_set_speed(uint32_t speed_hz)
{
    if (!s_present || speed_hz == 0U) {
        return;
    }
    spinand_lock();
    bsp_spi0_set_speed(speed_hz);
    s_stats.spi_hz = speed_hz;
    spinand_unlock();
}

const spinand_info_t *bsp_spinand_get_info(void)
{
    return s_present ? &s_info : NULL;
}

bool bsp_spinand_get_unique_id(uint8_t out_uid[16])
{
#if !defined(EPASS_SPL_BUILD)
    if (!s_uid_valid) {
        return false;
    }
    if (out_uid) {
        memcpy(out_uid, s_uid, sizeof(s_uid));
    }
    return true;
#else
    (void)out_uid;
    return false;
#endif
}

void bsp_spinand_get_stats(spinand_stats_t *out)
{
    if (!out) {
        return;
    }
    spinand_lock();
    *out = s_stats;
    spinand_unlock();
}

void bsp_spinand_reset_stats(void)
{
    spinand_lock();
    uint32_t hz = s_stats.spi_hz;
    memset(&s_stats, 0, sizeof(s_stats));
    s_stats.spi_hz = hz;
    spinand_unlock();
}

static int spinand_read_page_locked(uint32_t page, uint32_t col, void *buf, size_t len, uint8_t *ecc_status)
{
    uint32_t lpage;
    uint8_t read_cmd[4];
    uint8_t cache_cmd[4];
    uint8_t st = 0;
    int rc;

    if (!s_present || page >= s_info.num_blocks * s_info.pages_per_block) {
        return -1;
    }
    if (spinand_select_die_for_page(page) != 0) {
        spinand_record_err(1U, page, -1, 0U);
        return -1;
    }

    lpage = die_local_page(page);
    read_cmd[0] = CMD_PAGE_READ;
    read_cmd[1] = (uint8_t)((lpage >> 16) & 0xFFU);
    read_cmd[2] = (uint8_t)((lpage >> 8) & 0xFFU);
    read_cmd[3] = (uint8_t)(lpage & 0xFFU);
    rc = bsp_spi0_cmd_write(read_cmd, 4, NULL, 0);
    if (rc != 0) {
        spinand_record_err(1U, page, rc, 0U);
        return rc;
    }

    rc = spinand_wait_ready(&st, 100000U);
    if (rc != 0) {
        spinand_record_err(1U, page, rc, st);
        return rc;
    }
    if (ecc_status) {
        *ecc_status = st & STATUS_ECC_MASK;
    }
    if ((st & STATUS_ECC_MASK) == STATUS_ECC_CORR) {
        s_stats.ecc_corrected++;
    }

    if (len >= 16U) {
        cache_cmd[0] = CMD_READ_FROM_CACHE_X2;
        cache_cmd[1] = (uint8_t)((col >> 8) & 0x0FU);
        cache_cmd[2] = (uint8_t)(col & 0xFFU);
        cache_cmd[3] = 0x00U; /* 1 dummy byte (8 clocks on 1-1-2) */
        rc = bsp_spi0_cmd_read_dual(cache_cmd, 4, (uint8_t *)buf, len);
    } else {
        cache_cmd[0] = CMD_READ_FROM_CACHE;
        cache_cmd[1] = (uint8_t)((col >> 8) & 0x0FU);
        cache_cmd[2] = (uint8_t)(col & 0xFFU);
        cache_cmd[3] = 0x00U; /* 1 dummy byte */
        rc = bsp_spi0_cmd_read(cache_cmd, 4, (uint8_t *)buf, len);
    }
    if (rc != 0) {
        spinand_record_err(1U, page, rc, st);
        return rc;
    }

    if ((st & STATUS_ECC_MASK) == STATUS_ECC_UNCOR) {
        spinand_record_err(1U, page, -5, st);
        return -5; /* uncorrectable ECC */
    }
    s_stats.read_ok++;
    return 0;
}

static void spinand_delay_ms(uint32_t ms)
{
#if !defined(EPASS_SPL_BUILD) && !defined(EPASS_HOST_TEST)
    if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
        vTaskDelay(pdMS_TO_TICKS(ms));
        return;
    }
#endif
    bsp_udelay(ms * 1000U);
}

/* Recover SPI0 + SPI-NAND state after a transient bus glitch (e.g. accidental FEL key press
 * pulling SPI0 lines while running). Re-enables on-die ECC & Winbond buffer read mode. */
static void spinand_recover_bus_locked(void)
{
    uint8_t rst = CMD_RESET;
    uint8_t cfg = 0;
    bsp_spi0_cs(false);
    spinand_delay_ms(5U);
    (void)bsp_spi0_cmd_write(&rst, 1, NULL, 0);
    spinand_delay_ms(2U);
    (void)spinand_wait_ready(NULL, 50000U);
    s_active_die = 0xFFFFFFFFUL;
    if (spinand_get_feature(REG_CONFIG, &cfg) == 0) {
        cfg |= CFG_ECC_ENABLE;
        if (s_info.id[0] == 0xEFU) {
            cfg |= CFG_WINBOND_BUF_READ;
        }
        (void)spinand_set_feature(REG_CONFIG, cfg);
    }
    if (!s_read_only) {
        (void)spinand_set_feature(REG_PROTECTION, 0x00U);
    }
}

int bsp_spinand_read_page(uint32_t page, uint32_t col, void *buf, size_t len, uint8_t *ecc_status)
{
    int rc = -1;
    spinand_lock();
    for (int attempt = 0; attempt < 4; attempt++) {
        rc = spinand_read_page_locked(page, col, buf, len, ecc_status);
        if (rc == 0) {
            break;
        }
        if (attempt < 3) {
            spinand_recover_bus_locked();
            spinand_delay_ms((uint32_t)(10U * (uint32_t)(attempt + 1)));
        }
    }
    spinand_unlock();
    return rc;
}

int bsp_spinand_read_oob(uint32_t page, uint32_t col, void *buf, size_t len)
{
    uint8_t ecc = 0;
    return bsp_spinand_read_page(page, s_info.page_size + col, buf, len, &ecc);
}

int bsp_spinand_is_bad_block(uint32_t block)
{
    uint8_t bbm[2] = {0xFFU, 0xFFU};
    if (!s_present || block >= s_info.num_blocks) {
        return 1;
    }
    /* Read raw OOB byte 0..1 on page 0 of block (ignore ECC fail if factory-marked bad) */
    uint32_t page = block * s_info.pages_per_block;
    int rc = bsp_spinand_read_oob(page, 0, bbm, 2);
    if (rc != 0 && rc != -5) {
        return 1;
    }
    return (bbm[0] != 0xFFU) ? 1 : 0;
}

int bsp_spinand_get_bad_block_count(void)
{
    if (!s_present || s_info.num_blocks == 0U) {
        return -1;
    }
    if (s_bad_block_count_cache >= 0) {
        return s_bad_block_count_cache;
    }
    int cnt = 0;
    for (uint32_t blk = 0U; blk < s_info.num_blocks; blk++) {
        if (bsp_spinand_is_bad_block(blk)) {
            cnt++;
        }
    }
    s_bad_block_count_cache = cnt;
    return cnt;
}

int bsp_spinand_erase_block(uint32_t block)
{
    uint32_t lpage;
    uint8_t cmd[4];
    uint8_t st = 0;
    int rc;

    if (!s_present || s_read_only || block >= s_info.num_blocks) {
        return -1;
    }
    spinand_lock();
    uint32_t page = block * s_info.pages_per_block;
    if (spinand_select_die_for_page(page) != 0) {
        spinand_unlock();
        return -1;
    }
    if (spinand_write_enable() != 0) {
        spinand_unlock();
        return -1;
    }

    lpage = die_local_page(page);
    cmd[0] = CMD_BLOCK_ERASE;
    cmd[1] = (uint8_t)((lpage >> 16) & 0xFFU);
    cmd[2] = (uint8_t)((lpage >> 8) & 0xFFU);
    cmd[3] = (uint8_t)(lpage & 0xFFU);
    rc = bsp_spi0_cmd_write(cmd, 4, NULL, 0);
    if (rc != 0) {
        spinand_record_err(3U, page, rc, 0U);
        spinand_unlock();
        return rc;
    }
    rc = spinand_wait_ready(&st, 200000U);
    if (rc != 0 || (st & STATUS_E_FAIL)) {
        int err_rc = (rc != 0) ? rc : -6;
        spinand_record_err(3U, page, err_rc, st);
        spinand_unlock();
        return -6;
    }
    s_stats.erase_ok++;
    spinand_unlock();
    return 0;
}

int bsp_spinand_program_page(uint32_t page, uint32_t col, const void *buf, size_t len)
{
    uint32_t lpage;
    uint8_t load_cmd[3];
    uint8_t exec_cmd[4];
    uint8_t st = 0;
    int rc;

    if (!s_present || s_read_only || page >= s_info.num_blocks * s_info.pages_per_block) {
        return -1;
    }
    spinand_lock();
    if (spinand_select_die_for_page(page) != 0) {
        spinand_unlock();
        return -1;
    }
    if (spinand_write_enable() != 0) {
        spinand_unlock();
        return -1;
    }

    load_cmd[0] = CMD_PROGRAM_LOAD;
    load_cmd[1] = (uint8_t)((col >> 8) & 0x0FU);
    load_cmd[2] = (uint8_t)(col & 0xFFU);
    rc = bsp_spi0_cmd_write(load_cmd, 3, (const uint8_t *)buf, len);
    if (rc != 0) {
        spinand_record_err(2U, page, rc, 0U);
        spinand_unlock();
        return rc;
    }

    lpage = die_local_page(page);
    exec_cmd[0] = CMD_PROGRAM_EXEC;
    exec_cmd[1] = (uint8_t)((lpage >> 16) & 0xFFU);
    exec_cmd[2] = (uint8_t)((lpage >> 8) & 0xFFU);
    exec_cmd[3] = (uint8_t)(lpage & 0xFFU);
    rc = bsp_spi0_cmd_write(exec_cmd, 4, NULL, 0);
    if (rc != 0) {
        spinand_record_err(2U, page, rc, 0U);
        spinand_unlock();
        return rc;
    }

    rc = spinand_wait_ready(&st, 100000U);
    if (rc != 0 || (st & STATUS_P_FAIL)) {
        int err_rc = (rc != 0) ? rc : -7;
        spinand_record_err(2U, page, err_rc, st);
        spinand_unlock();
        return -7;
    }
    s_stats.prog_ok++;
    spinand_unlock();
    return 0;
}

int bsp_spinand_mark_bad_block(uint32_t block)
{
    uint8_t marker[2] = { 0x00U, 0x00U };
    if (!s_present || s_read_only || block >= s_info.num_blocks) {
        return -1;
    }
    return bsp_spinand_program_page(block * s_info.pages_per_block, s_info.page_size, marker, 2);
}
