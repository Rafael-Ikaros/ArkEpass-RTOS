#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

#include "bl_diskio.h"
#include "bl_ui.h"
#include "bl_usb_msc.h"
#include "bootctrl.h"
#include "bsp_ccu.h"
#include "bsp_disp.h"
#include "bsp_intc.h"
#include "bsp_lradc.h"
#include "bsp_mmc.h"
#include "bsp_pwm.h"
#include "bsp_spinand.h"
#include "bsp_timer.h"
#include "bsp_uart.h"
#include "bsp_wdt.h"
#include "epass_fw_header.h"
#include "ff.h"
#include "nand_dhara.h"
#include "plat_soc.h"
#include "suniv_regs.h"
#include "syscfg.h"

extern void bl_chainload(uint32_t entry_addr);
extern void bl_jump_to_fel(void);

/* FreeRTOS static idle/timer memory */
static StaticTask_t s_idle_tcb;
static StackType_t  s_idle_stack[configMINIMAL_STACK_SIZE];
static StaticTask_t s_timer_tcb;
static StackType_t  s_timer_stack[configTIMER_TASK_STACK_DEPTH];

void vApplicationGetIdleTaskMemory(StaticTask_t **ppxIdleTaskTCBBuffer,
                                   StackType_t **ppxIdleTaskStackBuffer,
                                   configSTACK_DEPTH_TYPE *pulIdleTaskStackSize)
{
    *ppxIdleTaskTCBBuffer   = &s_idle_tcb;
    *ppxIdleTaskStackBuffer = s_idle_stack;
    *pulIdleTaskStackSize   = configMINIMAL_STACK_SIZE;
}

void vApplicationGetTimerTaskMemory(StaticTask_t **ppxTimerTaskTCBBuffer,
                                    StackType_t **ppxTimerTaskStackBuffer,
                                    configSTACK_DEPTH_TYPE *pulTimerTaskStackSize)
{
    *ppxTimerTaskTCBBuffer   = &s_timer_tcb;
    *ppxTimerTaskStackBuffer = s_timer_stack;
    *pulTimerTaskStackSize   = configTIMER_TASK_STACK_DEPTH;
}

void bsp_panic(const char *msg)
{
    portDISABLE_INTERRUPTS();
    bsp_uart0_puts("\n*** BOOTLOADER PANIC: ");
    bsp_uart0_puts(msg ? msg : "unknown");
    bsp_uart0_puts(" ***\n");
    bl_ui_draw_message("BOOTLOADER PANIC", msg ? msg : "fatal", "Press 'r' on UART0 to reboot", BL_COL_RED);
    for (;;) {
        int ch = bsp_uart0_getc_nonblock();
        if (ch == 'r' || ch == 'R') {
            bsp_wdt_reboot_now();
        }
    }
}

void vApplicationStackOverflowHook(TaskHandle_t xTask, char *pcTaskName)
{
    (void)xTask;
    bsp_panic(pcTaskName ? pcTaskName : "stack overflow");
}

void vApplicationMallocFailedHook(void)
{
    bsp_panic("malloc failed");
}

/* Minimal stubs so arch/arm926/syscalls.c & bsp_uart.c link without POSIX VFS or panic_screen */
int rtos_vfs_read(int fd, void *buf, size_t len)  { (void)fd; (void)buf; (void)len; return -1; }
int rtos_vfs_write(int fd, const void *buf, size_t len) { (void)fd; (void)buf; (void)len; return -1; }
int rtos_vfs_close(int fd)                        { (void)fd; return -1; }
int rtos_vfs_fstat(int fd, void *st)              { (void)fd; (void)st; return -1; }
long rtos_vfs_lseek(int fd, long off, int w)      { (void)fd; (void)off; (void)w; return -1; }
void bsp_disp_panic_screen(const char *title, const char *detail)
{
    bl_ui_draw_message(title ? title : "FAULT", detail ? detail : "", "Rebooting or press 'r'", BL_COL_RED);
}

/* ---------- Fast 256-entry IEEE CRC32 ---------- */
static uint32_t s_crc_tab[256];
static bool     s_crc_init = false;

static void crc32_init(void)
{
    if (s_crc_init) return;
    for (uint32_t i = 0; i < 256U; i++) {
        uint32_t c = i;
        for (int b = 0; b < 8; b++) {
            c = (c & 1U) ? (0xEDB88320UL ^ (c >> 1)) : (c >> 1);
        }
        s_crc_tab[i] = c;
    }
    s_crc_init = true;
}

static uint32_t crc32_update(uint32_t crc, const uint8_t *buf, size_t len)
{
    crc32_init();
    for (size_t i = 0; i < len; i++) {
        crc = s_crc_tab[(crc ^ buf[i]) & 0xFFU] ^ (crc >> 8);
    }
    return crc;
}

/* ---------- SPI-NAND / DHARA / FatFs mounting ---------- */
static FATFS            s_sd_fs;
static FATFS            s_nand_fs;
static nand_dhara_dev_t s_nand_dhara;
static bool             s_sd_ok = false;
static bool             s_nand_fs_ok = false;
static syscfg_data_t    s_cfg;

static int nand_is_bad_cb(void *ctx, uint32_t blk) { (void)ctx; return bsp_spinand_is_bad_block(blk); }
static void nand_mark_bad_cb(void *ctx, uint32_t blk) { (void)ctx; (void)bsp_spinand_mark_bad_block(blk); }
static int nand_erase_cb(void *ctx, uint32_t blk) { (void)ctx; return bsp_spinand_erase_block(blk); }
static int nand_prog_cb(void *ctx, uint32_t pg, const uint8_t *d)
{
    (void)ctx;
    const spinand_info_t *ni = bsp_spinand_get_info();
    return bsp_spinand_program_page(pg, 0U, d, ni ? ni->page_size : 2048U);
}
static int nand_read_cb(void *ctx, uint32_t pg, size_t off, size_t len, uint8_t *d)
{
    (void)ctx;
    return bsp_spinand_read_page(pg, (uint32_t)off, d, len, NULL);
}

static int bl_syscfg_read(void *ctx, int slot, void *buf, size_t len)
{
    const char *drv = (const char *)ctx;
    char path[48];
    FIL fil;
    UINT br = 0;
    memset(buf, 0, len);
    snprintf(path, sizeof(path), "%s/epass_cfg_%c.bin", drv, slot == 0 ? 'a' : 'b');
    if (f_open(&fil, path, FA_READ) != FR_OK) return -1;
    FRESULT fr = f_read(&fil, buf, (UINT)len, &br);
    f_close(&fil);
    return (fr == FR_OK &&
            (br == len || br == SYSCFG_V1_WIFI_SIZE || br == SYSCFG_V1_BASE_SIZE)) ? 0 : -1;
}

static int bl_syscfg_write(void *ctx, int slot, const void *buf, size_t len)
{
    const char *drv = (const char *)ctx;
    char path[48];
    FIL fil;
    UINT bw = 0;
    snprintf(path, sizeof(path), "%s/epass_cfg_%c.bin", drv, slot == 0 ? 'a' : 'b');
    if (f_open(&fil, path, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK) return -1;
    FRESULT fr = f_write(&fil, buf, (UINT)len, &bw);
    f_sync(&fil);
    f_close(&fil);
    if (drv && drv[0] == '1') {
        dhara_error_t derr = DHARA_E_NONE;
        (void)nand_dhara_sync(&s_nand_dhara, &derr);
    }
    return (fr == FR_OK && bw == len) ? 0 : -1;
}

static void mount_storage_and_cfg(void)
{
    syscfg_defaults(&s_cfg);

    if (bsp_mmc_init() == 0 && f_mount(&s_sd_fs, "0:", 1) == FR_OK) {
        s_sd_ok = true;
    }

    const spinand_info_t *ni = bsp_spinand_get_info();
    if (ni && ni->num_blocks > EPASS_NAND_DATA_START_BLOCK) {
        nand_raw_ops_t ops = {
            .page_size       = ni->page_size,
            .pages_per_block = ni->pages_per_block,
            .start_block     = EPASS_NAND_DATA_START_BLOCK,
            .num_blocks      = ni->num_blocks - EPASS_NAND_DATA_START_BLOCK,
            .read_only       = false,
            .is_bad          = nand_is_bad_cb,
            .mark_bad        = nand_mark_bad_cb,
            .erase           = nand_erase_cb,
            .prog            = nand_prog_cb,
            .read            = nand_read_cb,
            .ctx             = NULL,
        };
        if (nand_dhara_init(&s_nand_dhara, &ops, 4U) == 0) {
            bl_diskio_bind_nand(&s_nand_dhara);
            if (f_mount(&s_nand_fs, "1:", 1) == FR_OK) {
                s_nand_fs_ok = true;
            }
        }
    }

    const char *cfg_drv = s_nand_fs_ok ? "1:" : (s_sd_ok ? "0:" : NULL);
    if (cfg_drv) {
        syscfg_backend_t be = {
            .read_slot  = bl_syscfg_read,
            .write_slot = bl_syscfg_write,
            .ctx        = (void *)cfg_drv,
        };
        (void)syscfg_load(&be, &s_cfg);
    }
}

/* ---------- Bootctrl & Slot probing ---------- */
typedef struct {
    epass_bootctrl_t bc;
    bool slot_a_ok;
    bool slot_b_ok;
    bool sd_epfw_ok;
    char slot_a_tag[32];
    char slot_b_tag[32];
    char sd_tag[32];
} bl_state_t;

static bl_state_t s_st;
static epass_ramflash_job_t s_rfj;
static bool                 s_rfj_pending = false;

static bool read_bootctrl_bank(uint32_t blk, epass_bootctrl_t *out)
{
    const spinand_info_t *ni = bsp_spinand_get_info();
    if (!ni) return false;
    uint8_t buf[64];
    if (bsp_spinand_is_bad_block(blk)) return false;
    if (bsp_spinand_read_page(blk * ni->pages_per_block, 0U, buf, sizeof(buf), NULL) != 0) return false;
    memcpy(out, buf, sizeof(*out));
    return bootctrl_is_valid(out);
}

static int save_bootctrl(epass_bootctrl_t *bc)
{
    const spinand_info_t *ni = bsp_spinand_get_info();
    if (!ni || ni->page_size != 2048U) return -1;
    uint8_t *page = (uint8_t *)malloc(2048U);
    if (!page) return -1;

    int bank = bootctrl_seal_next(bc);
    uint32_t blk = (bank == 0) ? EPASS_NAND_BOOTCTRL_BLOCK_A : EPASS_NAND_BOOTCTRL_BLOCK_B;
    if (bsp_spinand_is_bad_block(blk)) {
        blk = (bank == 0) ? EPASS_NAND_BOOTCTRL_BLOCK_B : EPASS_NAND_BOOTCTRL_BLOCK_A;
        if (bsp_spinand_is_bad_block(blk)) {
            free(page);
            return -2;
        }
    }
    memset(page, 0xFF, 2048U);
    memcpy(page, bc, sizeof(*bc));
    bsp_spinand_set_read_only(false);
    int rc = bsp_spinand_erase_block(blk);
    if (rc == 0) {
        rc = bsp_spinand_program_page(blk * ni->pages_per_block, 0U, page, 2048U);
    }
    free(page);
    return rc;
}

static bool probe_nand_region_hdr(uint32_t start_blk, uint32_t num_blks, uint32_t soc_id, epass_fw_hdr_t *out)
{
    const spinand_info_t *ni = bsp_spinand_get_info();
    if (!ni || ni->page_size != 2048U) return false;
    for (uint32_t blk = start_blk; blk < start_blk + num_blks; blk++) {
        if (bsp_spinand_is_bad_block(blk)) continue;
        uint8_t buf[64];
        if (bsp_spinand_read_page(blk * ni->pages_per_block, 0U, buf, sizeof(buf), NULL) != 0) return false;
        epass_fw_hdr_t hdr;
        memcpy(&hdr, buf, sizeof(hdr));
        if (!epfw_header_is_valid(&hdr, soc_id)) return false;
        if (out) *out = hdr;
        return true;
    }
    return false;
}

static void refresh_state(void)
{
    const plat_soc_info_t *soc = plat_soc_get_info();
    memset(&s_st, 0, sizeof(s_st));

    epass_bootctrl_t ba, bb;
    bool va = read_bootctrl_bank(EPASS_NAND_BOOTCTRL_BLOCK_A, &ba);
    bool vb = read_bootctrl_bank(EPASS_NAND_BOOTCTRL_BLOCK_B, &bb);
    (void)bootctrl_select(va ? &ba : NULL, vb ? &bb : NULL, &s_st.bc, NULL);

    epass_fw_hdr_t ha, hb;
    if (probe_nand_region_hdr(EPASS_NAND_SLOT_A_START, EPASS_NAND_SLOT_NUM_BLOCKS, soc->soc_id, &ha)) {
        s_st.slot_a_ok = true;
        snprintf(s_st.slot_a_tag, sizeof(s_st.slot_a_tag), "%s", ha.build_tag);
    } else {
        snprintf(s_st.slot_a_tag, sizeof(s_st.slot_a_tag), "空 / 无效");
    }
    if (probe_nand_region_hdr(EPASS_NAND_SLOT_B_START, EPASS_NAND_SLOT_NUM_BLOCKS, soc->soc_id, &hb)) {
        s_st.slot_b_ok = true;
        snprintf(s_st.slot_b_tag, sizeof(s_st.slot_b_tag), "%s", hb.build_tag);
    } else {
        snprintf(s_st.slot_b_tag, sizeof(s_st.slot_b_tag), "空 / 无效");
    }

    if (bsp_mmc_is_present()) {
        uint8_t sec0[512];
        if (bsp_mmc_read_blocks(EPASS_SD_FW_SECTOR, 1U, sec0) == 0) {
            epass_fw_hdr_t hsd;
            memcpy(&hsd, sec0, sizeof(hsd));
            if (epfw_header_is_valid(&hsd, soc->soc_id)) {
                s_st.sd_epfw_ok = true;
                snprintf(s_st.sd_tag, sizeof(s_st.sd_tag), "%s", hsd.build_tag);
            }
        }
    }
    if (!s_st.sd_epfw_ok) {
        snprintf(s_st.sd_tag, sizeof(s_st.sd_tag), bsp_mmc_is_present() ? "TF 卡无系统镜像" : "未检测到 TF 卡");
    }
}

/* ---------- Chainload Slot A / Slot B / SD directly to 0x80008000 ---------- */
static bool boot_nand_slot(uint8_t slot)
{
    const plat_soc_info_t *soc = plat_soc_get_info();
    const spinand_info_t *ni = bsp_spinand_get_info();
    if (!ni) return false;

    uint32_t start_blk = (slot == 0U) ? EPASS_NAND_SLOT_A_START : EPASS_NAND_SLOT_B_START;
    uint32_t end_blk   = start_blk + EPASS_NAND_SLOT_NUM_BLOCKS;
    uint32_t blk       = start_blk;
    while (blk < end_blk && bsp_spinand_is_bad_block(blk)) blk++;
    if (blk >= end_blk) return false;

    static uint8_t pg[2048];
    if (bsp_spinand_read_page(blk * ni->pages_per_block, 0U, pg, 2048U, NULL) != 0) return false;
    epass_fw_hdr_t hdr;
    memcpy(&hdr, pg, sizeof(hdr));
    if (!epfw_header_is_valid(&hdr, soc->soc_id) || hdr.load_addr >= 0x81000000UL) {
        return false;
    }

    char sub[48];
    snprintf(sub, sizeof(sub), "正在加载槽位 %c...", slot == 0U ? 'A' : 'B');
    bl_ui_draw_progress("链式启动", sub, 0, hdr.build_tag);

    uint64_t t0 = bsp_timer_get_us64();
    uint8_t *dst = (uint8_t *)(uintptr_t)hdr.load_addr;
    uint32_t first = 2048U - sizeof(hdr);
    if (first > hdr.payload_len) first = hdr.payload_len;
    memcpy(dst, pg + sizeof(hdr), first);

    uint32_t copied = first;
    uint32_t p_in_blk = 1U;
    int last_pct = 0;

    while (copied < hdr.payload_len) {
        if (p_in_blk >= ni->pages_per_block) {
            p_in_blk = 0U;
            blk++;
            while (blk < end_blk && bsp_spinand_is_bad_block(blk)) blk++;
            if (blk >= end_blk) return false;
        }
        uint32_t rem = hdr.payload_len - copied;
        uint32_t phys = blk * ni->pages_per_block + p_in_blk;
        if (rem >= 2048U) {
            if (bsp_spinand_read_page(phys, 0U, dst + copied, 2048U, NULL) != 0) return false;
            copied += 2048U;
        } else {
            if (bsp_spinand_read_page(phys, 0U, pg, 2048U, NULL) != 0) return false;
            memcpy(dst + copied, pg, rem);
            copied += rem;
        }
        p_in_blk++;
        int pct = (int)((uint64_t)copied * 90ULL / hdr.payload_len);
        if (pct >= last_pct + 10) {
            last_pct = pct;
            bl_ui_draw_progress("链式启动", sub, pct, hdr.build_tag);
        }
    }

    bl_ui_draw_progress("链式启动", "正在校验 CRC32...", 95, hdr.build_tag);
    uint32_t got = crc32_update(0xFFFFFFFFUL, dst, hdr.payload_len) ^ 0xFFFFFFFFUL;
    if (got != hdr.payload_crc) {
        printf("[bl] Slot %c CRC mismatch (got=0x%08lx exp=0x%08lx)\n",
               slot == 0U ? 'A' : 'B', (unsigned long)got, (unsigned long)hdr.payload_crc);
        return false;
    }

    uint32_t dt_ms = (uint32_t)((bsp_timer_get_us64() - t0) / 1000ULL);
    epass_boot_handoff_t *ho = (epass_boot_handoff_t *)(uintptr_t)EPASS_BOOT_HANDOFF_ADDR;
    memset(ho, 0, sizeof(*ho));
    ho->booted_slot  = slot;
    ho->boot_source  = (slot == 0U) ? EPASS_BOOT_SRC_NAND_A : EPASS_BOOT_SRC_NAND_B;
    ho->dram_mib     = soc->dram_mib;
    ho->soc_id       = soc->soc_id;
    ho->spl_load_ms  = dt_ms;
    ho->bootctrl_seq = s_st.bc.seq;
    snprintf(ho->build_tag, sizeof(ho->build_tag), "%s", hdr.build_tag);
    boot_handoff_seal(ho);

    bl_usb_msc_stop();
    printf("[bl] Jumping to Slot %c @ 0x%08lx (%lu ms, %s)\n",
           slot == 0U ? 'A' : 'B', (unsigned long)hdr.entry_addr, (unsigned long)dt_ms, hdr.build_tag);
    bsp_udelay(10000);
    bl_chainload(hdr.entry_addr);
    return true;
}

static bool boot_sd_card(void)
{
    if (!bsp_mmc_is_present() && bsp_mmc_init() != 0) return false;
    const plat_soc_info_t *soc = plat_soc_get_info();
    uint8_t sec0[512];
    if (bsp_mmc_read_blocks(EPASS_SD_FW_SECTOR, 1U, sec0) != 0) return false;
    epass_fw_hdr_t hdr;
    memcpy(&hdr, sec0, sizeof(hdr));
    if (!epfw_header_is_valid(&hdr, soc->soc_id) || hdr.load_addr >= 0x81000000UL) return false;

    bl_ui_draw_progress("链式启动", "正在加载 TF 卡系统...", 10, hdr.build_tag);
    uint64_t t0 = bsp_timer_get_us64();
    uint8_t *dst = (uint8_t *)(uintptr_t)hdr.load_addr;
    uint32_t first = 512U - sizeof(hdr);
    if (first > hdr.payload_len) first = hdr.payload_len;
    memcpy(dst, sec0 + sizeof(hdr), first);

    uint32_t copied = first;
    uint32_t lba = EPASS_SD_FW_SECTOR + 1U;
    int last_pct = 10;
    while (copied < hdr.payload_len) {
        uint32_t rem = hdr.payload_len - copied;
        if (rem >= 512U) {
            uint32_t blks = rem / 512U;
            if (blks > 64U) blks = 64U;
            if (bsp_mmc_read_blocks(lba, blks, dst + copied) != 0) return false;
            copied += blks * 512U;
            lba += blks;
        } else {
            if (bsp_mmc_read_blocks(lba, 1U, sec0) != 0) return false;
            memcpy(dst + copied, sec0, rem);
            copied += rem;
            lba++;
        }
        int pct = 10 + (int)((uint64_t)copied * 80ULL / hdr.payload_len);
        if (pct >= last_pct + 10) {
            last_pct = pct;
            bl_ui_draw_progress("链式启动", "正在加载 TF 卡系统...", pct, hdr.build_tag);
        }
    }

    bl_ui_draw_progress("链式启动", "正在校验 CRC32...", 95, hdr.build_tag);
    uint32_t got = crc32_update(0xFFFFFFFFUL, dst, hdr.payload_len) ^ 0xFFFFFFFFUL;
    if (got != hdr.payload_crc) {
        printf("[bl] SD CRC mismatch (got=0x%08lx exp=0x%08lx)\n",
               (unsigned long)got, (unsigned long)hdr.payload_crc);
        return false;
    }

    uint32_t dt_ms = (uint32_t)((bsp_timer_get_us64() - t0) / 1000ULL);
    epass_boot_handoff_t *ho = (epass_boot_handoff_t *)(uintptr_t)EPASS_BOOT_HANDOFF_ADDR;
    memset(ho, 0, sizeof(*ho));
    ho->booted_slot  = 0U;
    ho->boot_source  = EPASS_BOOT_SRC_SD;
    ho->dram_mib     = soc->dram_mib;
    ho->soc_id       = soc->soc_id;
    ho->spl_load_ms  = dt_ms;
    snprintf(ho->build_tag, sizeof(ho->build_tag), "%s", hdr.build_tag);
    boot_handoff_seal(ho);

    bl_usb_msc_stop();
    printf("[bl] Jumping to SD EPFW @ 0x%08lx (%lu ms)\n", (unsigned long)hdr.entry_addr, (unsigned long)dt_ms);
    bsp_udelay(10000);
    bl_chainload(hdr.entry_addr);
    return true;
}

/* ---------- SPI-NAND Region Flasher (Slot A / Slot B / Bootloader) ---------- */
static int flash_nand_from_file(const char *path, uint32_t start_blk, uint32_t num_blks,
                                uint32_t file_off, uint32_t total_len,
                                uint32_t expected_crc, const char *label)
{
    const spinand_info_t *ni = bsp_spinand_get_info();
    if (!ni || ni->page_size != 2048U) return -1;

    FIL fil;
    if (f_open(&fil, path, FA_READ) != FR_OK) return -2;

    uint8_t *page = (uint8_t *)malloc(2048U);
    if (!page) { f_close(&fil); return -3; }

    /* Pass 1: Pre-flash full CRC32 verification */
    bl_ui_draw_progress("正在校验更新包", label, 5, "擦除闪存前进行完整 CRC32 校验...");
    if (f_lseek(&fil, file_off) != FR_OK) { free(page); f_close(&fil); return -4; }
    uint32_t crc = 0xFFFFFFFFUL;
    uint32_t rem = total_len;
    while (rem > 0U) {
        UINT chunk = rem > 2048U ? 2048U : (UINT)rem;
        UINT br = 0;
        if (f_read(&fil, page, chunk, &br) != FR_OK || br != chunk) {
            free(page); f_close(&fil); return -5;
        }
        crc = crc32_update(crc, page, br);
        rem -= br;
    }
    crc ^= 0xFFFFFFFFUL;
    if (expected_crc != 0U && crc != expected_crc) {
        printf("[bl] Pre-flash CRC mismatch (got=0x%08lx exp=0x%08lx)\n",
               (unsigned long)crc, (unsigned long)expected_crc);
        free(page); f_close(&fil); return -6;
    }

    /* Pass 2: Erase & program with bad-block skipping */
    bsp_spinand_set_read_only(false);
    if (f_lseek(&fil, file_off) != FR_OK) { free(page); f_close(&fil); return -7; }

    uint32_t end_blk = start_blk + num_blks;
    uint32_t blk = start_blk;
    uint32_t p_in_blk = 0U;
    uint32_t written = 0U;
    int last_pct = -1;

    while (written < total_len) {
        if (p_in_blk == 0U) {
            while (blk < end_blk && bsp_spinand_is_bad_block(blk)) blk++;
            if (blk >= end_blk) { free(page); f_close(&fil); return -8; }
            if (bsp_spinand_erase_block(blk) != 0) {
                blk++;
                continue;
            }
        }
        uint32_t take = total_len - written;
        if (take > 2048U) take = 2048U;
        memset(page, 0xFF, 2048U);
        UINT br = 0;
        if (f_read(&fil, page, (UINT)take, &br) != FR_OK || br != take) {
            free(page); f_close(&fil); return -9;
        }
        if (bsp_spinand_program_page(blk * ni->pages_per_block + p_in_blk, 0U, page, 2048U) != 0) {
            free(page); f_close(&fil); return -10;
        }
        written += take;
        p_in_blk++;
        if (p_in_blk >= ni->pages_per_block) {
            p_in_blk = 0U;
            blk++;
        }
        int pct = 10 + (int)((uint64_t)written * 70ULL / total_len);
        if (pct >= last_pct + 5) {
            last_pct = pct;
            bl_ui_draw_progress("正在刷写闪存", label, pct, path);
        }
    }
    f_close(&fil);

    /* Pass 3: Full SPI-NAND readback CRC32 verification */
    bl_ui_draw_progress("正在回读校验", label, 85, "全量回读已写入闪存页校验中...");
    uint32_t rb_crc = 0xFFFFFFFFUL;
    uint32_t verified = 0U;
    blk = start_blk;
    p_in_blk = 0U;
    while (verified < total_len) {
        if (p_in_blk == 0U) {
            while (blk < end_blk && bsp_spinand_is_bad_block(blk)) blk++;
            if (blk >= end_blk) { free(page); return -11; }
        }
        uint32_t take = total_len - verified;
        if (take > 2048U) take = 2048U;
        if (bsp_spinand_read_page(blk * ni->pages_per_block + p_in_blk, 0U, page, 2048U, NULL) != 0) {
            free(page); return -12;
        }
        rb_crc = crc32_update(rb_crc, page, take);
        verified += take;
        p_in_blk++;
        if (p_in_blk >= ni->pages_per_block) {
            p_in_blk = 0U;
            blk++;
        }
    }
    free(page);
    rb_crc ^= 0xFFFFFFFFUL;
    if (rb_crc != crc) {
        printf("[bl] Readback CRC mismatch (rb=0x%08lx src=0x%08lx)\n",
               (unsigned long)rb_crc, (unsigned long)crc);
        return -13;
    }

    bl_ui_draw_progress("刷写完成", label, 100, "CRC32 回读校验 100% 通过！");
    printf("[bl] Flashed %s -> blk %lu (%lu B, crc=0x%08lx) OK!\n",
           label, (unsigned long)start_blk, (unsigned long)total_len, (unsigned long)rb_crc);
    return 0;
}

/* ---------- RAM-Assisted 50 MHz High-Speed SPI-NAND Flasher ("RFJ1") ---------- */
static int flash_nand_from_ram(const uint8_t *src, uint32_t total_len,
                               uint32_t start_blk, uint32_t num_blks,
                               bool already_erased,
                               int pct_start, int pct_end,
                               const char *title, const char *label)
{
    const spinand_info_t *ni = bsp_spinand_get_info();
    if (!ni || ni->page_size != 2048U || !src || total_len == 0U) return -1;

    uint8_t *page = (uint8_t *)malloc(2048U);
    if (!page) return -2;

    uint32_t src_crc = crc32_update(0xFFFFFFFFUL, src, total_len) ^ 0xFFFFFFFFUL;
    uint32_t end_blk = start_blk + num_blks;
    uint32_t blk = start_blk;
    uint32_t p_in_blk = 0U;
    uint32_t written = 0U;
    int last_pct = -1;

    bsp_spinand_set_read_only(false);
    while (written < total_len) {
        if (p_in_blk == 0U) {
            while (blk < end_blk && bsp_spinand_is_bad_block(blk)) blk++;
            if (blk >= end_blk) { free(page); return -3; }
            if (!already_erased) {
                if (bsp_spinand_erase_block(blk) != 0) {
                    blk++;
                    continue;
                }
            }
        }
        uint32_t take = total_len - written;
        if (take > 2048U) take = 2048U;
        if (take == 2048U) {
            if (bsp_spinand_program_page(blk * ni->pages_per_block + p_in_blk, 0U,
                                         src + written, 2048U) != 0) {
                free(page);
                return -4;
            }
        } else {
            memset(page, 0xFF, 2048U);
            memcpy(page, src + written, take);
            if (bsp_spinand_program_page(blk * ni->pages_per_block + p_in_blk, 0U,
                                         page, 2048U) != 0) {
                free(page);
                return -4;
            }
        }
        written += take;
        p_in_blk++;
        if (p_in_blk >= ni->pages_per_block) {
            p_in_blk = 0U;
            blk++;
        }
        int span = (pct_end > pct_start) ? (pct_end - pct_start) : 1;
        int pct = pct_start + (int)((uint64_t)written * (uint64_t)(span * 3 / 4) / total_len);
        if (pct >= last_pct + 4) {
            last_pct = pct;
            bl_ui_draw_progress(title, label, pct, "50 MHz SPI0 高速写入中...");
        }
    }

    /* Full 50 MHz Dual-RX readback CRC32 verification */
    uint32_t rb_crc = 0xFFFFFFFFUL;
    uint32_t verified = 0U;
    blk = start_blk;
    p_in_blk = 0U;
    while (verified < total_len) {
        if (p_in_blk == 0U) {
            while (blk < end_blk && bsp_spinand_is_bad_block(blk)) blk++;
            if (blk >= end_blk) { free(page); return -5; }
        }
        uint32_t take = total_len - verified;
        if (take > 2048U) take = 2048U;
        if (bsp_spinand_read_page(blk * ni->pages_per_block + p_in_blk, 0U, page, 2048U, NULL) != 0) {
            free(page);
            return -6;
        }
        rb_crc = crc32_update(rb_crc, page, take);
        verified += take;
        p_in_blk++;
        if (p_in_blk >= ni->pages_per_block) {
            p_in_blk = 0U;
            blk++;
        }
    }
    free(page);
    rb_crc ^= 0xFFFFFFFFUL;
    if (rb_crc != src_crc) {
        printf("[RFJ] %s CRC mismatch (rb=0x%08lx src=0x%08lx)\n",
               label, (unsigned long)rb_crc, (unsigned long)src_crc);
        return -7;
    }
    bl_ui_draw_progress(title, label, pct_end, "50 MHz 回读 CRC32 校验通过！");
    printf("[RFJ] %s -> blk %lu (%lu B, crc=0x%08lx) OK\n",
           label, (unsigned long)start_blk, (unsigned long)total_len, (unsigned long)rb_crc);
    return 0;
}

static bool bl_is_safe_theme_filename(const char *name)
{
    if (!name || name[0] == '\0') return false;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) return false;
    size_t len = 0U;
    for (const char *p = name; *p != '\0'; p++) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20U || c == 0x7FU || c == '/' || c == '\\' || c == ':') {
            return false;
        }
        len++;
        if (len >= 40U) return false;
    }
    if (strstr(name, "..") != NULL) return false;
    return len > 0U;
}

static int bl_install_ram_theme_pack(const epass_ramflash_job_t *job,
                                     char *out_theme_id, size_t out_sz)
{
    if (!job || job->theme_size == 0U) {
        return -1;
    }
    if (job->theme_size < sizeof(epass_theme_pack_hdr_t) ||
        job->theme_size > EPASS_RAMFLASH_THEME_MAX_SIZE) {
        printf("[RFJ] Theme pack size out of range (%lu B)\n", (unsigned long)job->theme_size);
        return -2;
    }
    const plat_soc_info_t *soc = plat_soc_get_info();
    uint64_t dram_bytes = (soc && soc->dram_mib >= 32U)
        ? ((uint64_t)soc->dram_mib * 1024ULL * 1024ULL)
        : (32ULL * 1024ULL * 1024ULL);
    uint64_t dram_end = 0x80000000ULL + dram_bytes;
    uint64_t t_start = (uint64_t)job->theme_addr;
    uint64_t t_end   = t_start + (uint64_t)job->theme_size;
    uint64_t j_start = (uint64_t)EPASS_RAMFLASH_JOB_ADDR;
    uint64_t j_end   = j_start + sizeof(epass_ramflash_job_t);

    if (t_start < 0x80000000ULL || t_end > dram_end || t_end < t_start ||
        (t_start < j_end && t_end > j_start)) {
        printf("[RFJ] Theme pack DRAM range invalid (0x%08lx + %lu)\n",
               (unsigned long)job->theme_addr, (unsigned long)job->theme_size);
        return -3;
    }

    const uint8_t *blob = (const uint8_t *)(uintptr_t)job->theme_addr;
    uint32_t blob_crc = crc32_update(0xFFFFFFFFUL, blob, job->theme_size) ^ 0xFFFFFFFFUL;
    if (blob_crc != job->theme_crc32) {
        printf("[RFJ] Theme pack CRC32 mismatch (got=0x%08lx exp=0x%08lx)\n",
               (unsigned long)blob_crc, (unsigned long)job->theme_crc32);
        return -4;
    }

    epass_theme_pack_hdr_t hdr;
    memcpy(&hdr, blob, sizeof(hdr));
    if (hdr.magic != EPASS_THEME_PACK_MAGIC || hdr.version != EPASS_THEME_PACK_VERSION) {
        printf("[RFJ] Theme pack bad magic/version (0x%08lx v%lu)\n",
               (unsigned long)hdr.magic, (unsigned long)hdr.version);
        return -5;
    }
    uint32_t expect_hcrc = crc32_update(0xFFFFFFFFUL, (const uint8_t *)&hdr,
                                        offsetof(epass_theme_pack_hdr_t, header_crc32)) ^ 0xFFFFFFFFUL;
    if (hdr.header_crc32 != expect_hcrc) {
        printf("[RFJ] Theme pack header CRC mismatch (got=0x%08lx exp=0x%08lx)\n",
               (unsigned long)hdr.header_crc32, (unsigned long)expect_hcrc);
        return -6;
    }
    if (hdr.total_size != job->theme_size ||
        hdr.file_count == 0U || hdr.file_count > EPASS_THEME_PACK_MAX_FILES) {
        printf("[RFJ] Theme pack invalid total_size=%lu or file_count=%lu\n",
               (unsigned long)hdr.total_size, (unsigned long)hdr.file_count);
        return -7;
    }
    if (hdr.theme_id[EPASS_THEME_ID_MAX] != '\0' || !syscfg_is_valid_theme_id(hdr.theme_id)) {
        printf("[RFJ] Theme pack invalid theme_id\n");
        return -8;
    }

    uint64_t data_region_start = (uint64_t)sizeof(epass_theme_pack_hdr_t) +
                                 (uint64_t)hdr.file_count * (uint64_t)sizeof(epass_theme_pack_entry_t);
    if (data_region_start > (uint64_t)hdr.total_size) {
        printf("[RFJ] Theme pack entry table exceeds total_size\n");
        return -9;
    }
    uint32_t pay_crc = crc32_update(0xFFFFFFFFUL, blob + (size_t)data_region_start,
                                    hdr.total_size - (uint32_t)data_region_start) ^ 0xFFFFFFFFUL;
    if (pay_crc != hdr.payload_crc32) {
        printf("[RFJ] Theme pack payload CRC mismatch (got=0x%08lx exp=0x%08lx)\n",
               (unsigned long)pay_crc, (unsigned long)hdr.payload_crc32);
        return -10;
    }

    bl_ui_draw_progress("极速烧录模式", "正在写入外置主题包...", 92, hdr.theme_id);
    (void)f_mkdir("1:/themes");
    char dir_path[64];
    snprintf(dir_path, sizeof(dir_path), "1:/themes/%s", hdr.theme_id);
    (void)f_mkdir(dir_path);

    const uint8_t *ent_ptr = blob + sizeof(epass_theme_pack_hdr_t);
    for (uint32_t i = 0U; i < hdr.file_count; i++) {
        epass_theme_pack_entry_t ent;
        memcpy(&ent, ent_ptr + (size_t)i * sizeof(ent), sizeof(ent));
        if (ent.filename[sizeof(ent.filename) - 1U] != '\0' ||
            !bl_is_safe_theme_filename(ent.filename)) {
            printf("[RFJ] Theme pack entry %lu unsafe filename\n", (unsigned long)i);
            return -11;
        }
        uint64_t off64 = (uint64_t)ent.data_offset;
        uint64_t sz64  = (uint64_t)ent.data_size;
        if (off64 < data_region_start || off64 + sz64 > (uint64_t)hdr.total_size || off64 + sz64 < off64) {
            printf("[RFJ] Theme pack entry '%s' out of bounds\n", ent.filename);
            return -12;
        }
        const uint8_t *fdata = blob + ent.data_offset;
        uint32_t fcrc = crc32_update(0xFFFFFFFFUL, fdata, ent.data_size) ^ 0xFFFFFFFFUL;
        if (fcrc != ent.data_crc32) {
            printf("[RFJ] Theme pack entry '%s' CRC mismatch\n", ent.filename);
            return -13;
        }

        char fpath[112];
        snprintf(fpath, sizeof(fpath), "1:/themes/%s/%s", hdr.theme_id, ent.filename);
        FIL fil;
        if (f_open(&fil, fpath, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK) {
            printf("[RFJ] Theme pack open failed: %s\n", fpath);
            return -14;
        }
        uint32_t written = 0U;
        while (written < ent.data_size) {
            uint32_t chunk = ent.data_size - written;
            if (chunk > 16384U) chunk = 16384U;
            UINT bw = 0;
            FRESULT fr = f_write(&fil, fdata + written, chunk, &bw);
            if (fr != FR_OK || bw != chunk) {
                f_close(&fil);
                printf("[RFJ] Theme pack write failed: %s (fr=%d)\n", fpath, (int)fr);
                return -15;
            }
            written += chunk;
        }
        if (f_sync(&fil) != FR_OK) {
            f_close(&fil);
            printf("[RFJ] Theme pack sync failed: %s\n", fpath);
            return -16;
        }
        f_close(&fil);
    }

    dhara_error_t derr = DHARA_E_NONE;
    (void)nand_dhara_sync(&s_nand_dhara, &derr);

    if (out_theme_id && out_sz > 0U) {
        snprintf(out_theme_id, out_sz, "%s", hdr.theme_id);
    }
    printf("[RFJ] Theme pack '%s' installed (%lu files, %lu B)\n",
           hdr.theme_id, (unsigned long)hdr.file_count, (unsigned long)hdr.total_size);
    return 0;
}

static int bl_execute_ramflash_job(const epass_ramflash_job_t *job)
{
    uint64_t t0 = bsp_timer_get_us64();
    const spinand_info_t *ni = bsp_spinand_get_info();
    const plat_soc_info_t *soc = plat_soc_get_info();
    if (!ni || ni->page_size != 2048U) {
        bl_ui_draw_message("极速烧录失败", "未检测到板载 SPI-NAND 闪存", "请检查供电或确认闪存焊接", BL_COL_RED);
        return -1;
    }

    const uint8_t *epu = (const uint8_t *)(uintptr_t)job->epu_addr;
    bl_ui_draw_progress("极速烧录模式", "正在校验内存固件包...", 4, "USB 高速直传完成，启动 50 MHz 板端刷写");

    uint32_t got_crc = crc32_update(0xFFFFFFFFUL, epu, job->epu_size) ^ 0xFFFFFFFFUL;
    if (got_crc != job->epu_crc32) {
        printf("[RFJ] EPU RAM CRC mismatch (got=0x%08lx exp=0x%08lx)\n",
               (unsigned long)got_crc, (unsigned long)job->epu_crc32);
        bl_ui_draw_message("极速烧录失败", "内存固件包 CRC32 校验失败", "请重新执行烧录", BL_COL_RED);
        return -2;
    }

    epass_epu_hdr_t ehdr;
    memcpy(&ehdr, epu, sizeof(ehdr));
    const epass_epu_entry_t *ent = epu_find_soc_entry(&ehdr, soc->soc_id);
    if (!ent) {
        bl_ui_draw_message("极速烧录失败", "固件包不含当前芯片架构镜像", "请检查 .epu 固件包", BL_COL_RED);
        return -3;
    }
    if ((uint64_t)ent->epfw_offset + ent->epfw_size > job->epu_size ||
        (ent->spl_size > 0U && (uint64_t)ent->spl_offset + ent->spl_size > job->epu_size) ||
        (ehdr.bl_size > 0U && (uint64_t)ehdr.bl_offset + ehdr.bl_size > job->epu_size)) {
        bl_ui_draw_message("极速烧录失败", "固件包内部偏移越界", "文件可能损坏", BL_COL_RED);
        return -4;
    }

    bool erase_all = (job->flags & EPASS_RAMFLASH_FLAG_ERASE_ALL) != 0U;
    bool preconfig = (job->flags & EPASS_RAMFLASH_FLAG_PRECONFIG) != 0U;

    bsp_spinand_set_read_only(false);

    /* 1. Optional Whole-Chip SPI-NAND Erase (0 .. num_blocks-1, skipping factory bad blocks) */
    if (erase_all) {
        uint32_t bad_cnt = 0U;
        uint32_t total_blks = ni->num_blocks;
        printf("[RFJ] Whole-chip erasing %lu blocks (%lu MiB)...\n",
               (unsigned long)total_blks,
               (unsigned long)((total_blks * ni->pages_per_block * ni->page_size) / (1024U * 1024U)));
        for (uint32_t blk = 0U; blk < total_blks; blk++) {
            if (bsp_spinand_is_bad_block(blk)) {
                bad_cnt++;
                continue;
            }
            (void)bsp_spinand_erase_block(blk);
            if ((blk & 63U) == 0U || blk + 1U == total_blks) {
                int pct = 6 + (int)((uint64_t)(blk + 1U) * 28ULL / total_blks);
                char sub[64];
                snprintf(sub, sizeof(sub), "整片擦除 %lu / %lu 块 (坏块=%lu)...",
                         (unsigned long)(blk + 1U), (unsigned long)total_blks, (unsigned long)bad_cnt);
                bl_ui_draw_progress("极速烧录模式", "正在整片擦除 SPI-NAND", pct, sub);
            }
        }
        printf("[RFJ] Whole-chip erase done (bad_blocks=%lu)\n", (unsigned long)bad_cnt);
    }

    /* 2. Write & verify SPL A (blk 0) and SPL B (blk 1) */
    if (ent->spl_size > 0U) {
        int rc = flash_nand_from_ram(epu + ent->spl_offset, ent->spl_size,
                                     0U, 1U, erase_all, 35, 40,
                                     "极速烧录模式", "写入引导 SPL A (0x000000)");
        if (rc != 0) return rc - 10;
        rc = flash_nand_from_ram(epu + ent->spl_offset, ent->spl_size,
                                 1U, 1U, erase_all, 40, 45,
                                 "极速烧录模式", "写入引导 SPL B (0x020000)");
        if (rc != 0) return rc - 20;
    }

    /* 3. Write & verify Standalone Bootloader (blk 4..7) */
    if (ehdr.bl_size > 0U) {
        int rc = flash_nand_from_ram(epu + ehdr.bl_offset, ehdr.bl_size,
                                     EPASS_NAND_BL_START, EPASS_NAND_BL_NUM_BLOCKS,
                                     erase_all, 45, 54,
                                     "极速烧录模式", "写入中文 Bootloader (0x080000)");
        if (rc != 0) return rc - 30;
    }

    /* 4. Write & verify Main FreeRTOS Slot A (blk 8..71) */
    {
        int rc = flash_nand_from_ram(epu + ent->epfw_offset, ent->epfw_size,
                                     EPASS_NAND_SLOT_A_START, EPASS_NAND_SLOT_NUM_BLOCKS,
                                     erase_all, 54, 84,
                                     "极速烧录模式", "写入主系统 Slot A (0x100000)");
        if (rc != 0) return rc - 40;
    }

    /* 5. Write clean bootctrl (Slot A active & confirmed, skip BL hotkey once on reboot) */
    epass_bootctrl_t bc;
    bootctrl_init_default(&bc);
    bc.active_slot = 0U;
    bc.confirmed_slot = 0U;
    bc.slot_a_crc = ent->epfw_crc32;
    bootctrl_request_skip_bl_key(&bc);
    (void)save_bootctrl(&bc);

    /* 6. Optional Pre-Configuration & External Theme Pack Installation (1:/themes/<id> + syscfg) */
    bool has_theme_pack = (job->theme_size > 0U);
    if (preconfig || has_theme_pack) {
        bl_ui_draw_progress("极速烧录模式", "正在写入预选硬件配置...", 88, "初始化 80 MiB 数据区并保存主板与屏驱配置");
        if (s_nand_fs_ok) {
            (void)f_mount(NULL, "1:", 0);
            nand_dhara_deinit(&s_nand_dhara);
            s_nand_fs_ok = false;
        }
        nand_raw_ops_t ops = {
            .page_size       = ni->page_size,
            .pages_per_block = ni->pages_per_block,
            .start_block     = EPASS_NAND_DATA_START_BLOCK,
            .num_blocks      = ni->num_blocks - EPASS_NAND_DATA_START_BLOCK,
            .read_only       = false,
            .is_bad          = nand_is_bad_cb,
            .mark_bad        = nand_mark_bad_cb,
            .erase           = nand_erase_cb,
            .prog            = nand_prog_cb,
            .read            = nand_read_cb,
            .ctx             = NULL,
        };
        if (nand_dhara_init(&s_nand_dhara, &ops, 4U) == 0) {
            bl_diskio_bind_nand(&s_nand_dhara);
            bool mounted = (!erase_all && f_mount(&s_nand_fs, "1:", 1) == FR_OK);
            if (!mounted) {
                static uint8_t s_rfj_work[4096];
                MKFS_PARM opt = { FM_ANY | FM_SFD, 0, 0, 0, 0 };
                if (f_mkfs("1:", &opt, s_rfj_work, sizeof(s_rfj_work)) == FR_OK &&
                    f_mount(&s_nand_fs, "1:", 1) == FR_OK) {
                    (void)f_setlabel("1:EPASS-NAND");
                    (void)f_mkdir("1:/assets");
                    (void)f_mkdir("1:/apps");
                    (void)f_mkdir("1:/dispimg");
                    (void)f_mkdir("1:/log");
                    (void)f_mkdir("1:/boot-animation");
                    (void)f_mkdir("1:/themes");
                    (void)f_mkdir("1:/update");
                    mounted = true;
                }
            }
            if (!mounted) {
                if (has_theme_pack) {
                    bl_ui_draw_message("极速烧录失败", "数据区挂载失败，无法写入主题包", "请重试或检查 SPI-NAND 状态", BL_COL_RED);
                    return -50;
                }
            } else {
                s_nand_fs_ok = true;
                (void)f_mkdir("1:/themes");

                char installed_tid[EPASS_THEME_ID_MAX + 1U];
                installed_tid[0] = '\0';
                if (has_theme_pack) {
                    int trc = bl_install_ram_theme_pack(job, installed_tid, sizeof(installed_tid));
                    if (trc != 0) {
                        char err_sub[64];
                        snprintf(err_sub, sizeof(err_sub), "主题包校验或写入失败 (rc=%d)", trc);
                        bl_ui_draw_message("极速烧录失败", "外置主题包写入失败", err_sub, BL_COL_RED);
                        return trc - 60;
                    }
                }

                syscfg_backend_t be = {
                    .read_slot  = bl_syscfg_read,
                    .write_slot = bl_syscfg_write,
                    .ctx        = (void *)"1:",
                };
                syscfg_data_t cfg;
                if (preconfig) {
                    syscfg_defaults(&cfg);
                    cfg.board_rev       = (job->board_rev <= EPASS_BOARD_REV_B0_1) ? job->board_rev : EPASS_BOARD_REV_0_6;
                    cfg.screen_type     = (job->screen_type <= EPASS_SCREEN_LCD10_SSD2828) ? job->screen_type : EPASS_SCREEN_LAOWU;
                    cfg.swap_br         = job->swap_br ? 1U : 0U;
                    cfg.brightness      = (job->brightness >= 1U && job->brightness <= 9U) ? (int32_t)job->brightness : 6;
                    cfg.hw_configured   = (job->boot_mode >= EPASS_RAMFLASH_BOOT_QUICK_START) ? 1U : 0U;
                    cfg.onboarding_done = (job->boot_mode >= EPASS_RAMFLASH_BOOT_MAIN_SCREEN) ? 1U : 0U;
                    if (job->boot_mode >= EPASS_RAMFLASH_BOOT_MAIN_SCREEN) {
                        cfg.first_boot_anim_done = 1U;
                        cfg.migration_flags |= SYSCFG_MIG_V150_CEREMONY;
                    }
                    if (cfg.board_rev == EPASS_BOARD_REV_B0_1) {
                        cfg.screen_type = EPASS_SCREEN_LCD10_SSD2828;
                        cfg.swap_br = syscfg_default_swap_br(EPASS_SCREEN_LCD10_SSD2828);
                        cfg.usb_mode = 5U; /* USB_SVC_MODE_EPASS (default EPM for all devices) */
                        cfg.hw_configured = 1U;
                        cfg.onboarding_done = 1U;
                        cfg.first_boot_anim_done = 1U;
                        cfg.migration_flags |= SYSCFG_MIG_V150_CEREMONY;
                    }
                } else if (syscfg_load(&be, &cfg) != 0) {
                    syscfg_defaults(&cfg);
                }

                if (installed_tid[0] != '\0') {
                    syscfg_set_active_theme(&cfg, installed_tid);
                    cfg.ui_theme = (strcmp(installed_tid, "prts") == 0) ? 1U : 0U;
                } else {
                    syscfg_set_active_theme(&cfg, "prts");
                    cfg.ui_theme = 1U;
                }

                if (syscfg_save(&be, &cfg) != 0) {
                    printf("[RFJ] WARNING: syscfg_save failed!\n");
                } else {
                    printf("[RFJ] Preconfig saved: rev=v%s screen=%s swap=%lu boot_mode=%u theme=%s\n",
                           syscfg_board_rev_name(cfg.board_rev),
                           syscfg_screen_name(cfg.screen_type),
                           (unsigned long)cfg.swap_br,
                           (unsigned)job->boot_mode,
                           syscfg_get_active_theme(&cfg));
                }
            }
        } else if (has_theme_pack) {
            bl_ui_draw_message("极速烧录失败", "FTL 初始化失败，无法写入主题包", "请检查 SPI-NAND 状态", BL_COL_RED);
            return -51;
        }
    }

    uint32_t dt_ms = (uint32_t)((bsp_timer_get_us64() - t0) / 1000ULL);
    char done_sub[80];
    snprintf(done_sub, sizeof(done_sub), "全部写入并 100%% 校验通过，用时 %lu.%01lu 秒！",
             (unsigned long)(dt_ms / 1000U), (unsigned long)((dt_ms % 1000U) / 100U));
    bl_ui_draw_progress("极速烧录完成",
                        preconfig ? "预配置已生效，即将重启..." : "即将重启进入新系统...",
                        100, done_sub);
    printf("[RFJ] DONE OK in %lu ms\n", (unsigned long)dt_ms);
    return 0;
}

static int flash_package_to_slot(const char *path, int target_slot /* 0=A, 1=B, -1=inactive, 2=BL */)
{
    const plat_soc_info_t *soc = plat_soc_get_info();
    FIL fil;
    if (f_open(&fil, path, FA_READ) != FR_OK) return -1;

    uint8_t hdr_buf[192];
    UINT br = 0;
    if (f_read(&fil, hdr_buf, sizeof(hdr_buf), &br) != FR_OK || br < sizeof(epass_fw_hdr_t)) {
        f_close(&fil);
        return -2;
    }
    uint32_t fsize = (uint32_t)f_size(&fil);

    uint32_t magic = 0;
    memcpy(&magic, hdr_buf, 4);

    uint32_t fw_off = 0, fw_len = 0, fw_crc = 0;
    epass_fw_hdr_t fw_hdr;
    bool is_epu = false;

    if (magic == EPASS_EPU_MAGIC && br >= sizeof(epass_epu_hdr_t)) {
        epass_epu_hdr_t epu;
        memcpy(&epu, hdr_buf, sizeof(epu));
        if (target_slot == 2) {
            if (!epu_header_is_valid(&epu) || epu.bl_size == 0U || epu.bl_offset + epu.bl_size > fsize) {
                f_close(&fil);
                return -3;
            }
            fw_off = epu.bl_offset;
            fw_len = epu.bl_size;
            fw_crc = epu.bl_crc32;
        } else {
            const epass_epu_entry_t *ent = epu_find_soc_entry(&epu, soc->soc_id);
            if (!ent || ent->epfw_offset + ent->epfw_size > fsize) {
                f_close(&fil);
                return -4;
            }
            fw_off = ent->epfw_offset;
            fw_len = ent->epfw_size;
            fw_crc = ent->epfw_crc32;
        }
        is_epu = true;
        if (f_lseek(&fil, fw_off) != FR_OK || f_read(&fil, &fw_hdr, sizeof(fw_hdr), &br) != FR_OK || br != sizeof(fw_hdr)) {
            f_close(&fil);
            return -5;
        }
    } else if (magic == EPASS_FW_MAGIC) {
        memcpy(&fw_hdr, hdr_buf, sizeof(fw_hdr));
        fw_off = 0U;
        fw_len = sizeof(epass_fw_hdr_t) + fw_hdr.payload_len;
        fw_crc = 0U;
    } else {
        f_close(&fil);
        return -6;
    }
    f_close(&fil);

    if (!epfw_header_is_valid(&fw_hdr, soc->soc_id)) {
        return -7;
    }

    if (target_slot == 2) {
        if (fw_hdr.load_addr != EPASS_BL_LOAD_ADDR || fw_len > EPASS_NAND_BL_NUM_BLOCKS * 128U * 1024U) {
            return -8;
        }
        return flash_nand_from_file(path, EPASS_NAND_BL_START, EPASS_NAND_BL_NUM_BLOCKS,
                                    fw_off, fw_len, fw_crc, "引导程序 (Blocks 4..7)");
    }

    uint8_t slot = (target_slot < 0) ? (uint8_t)((s_st.bc.active_slot ^ 1U) & 1U) : (uint8_t)(target_slot & 1U);
    if (!s_st.slot_a_ok && target_slot < 0) slot = 0U;
    uint32_t start_blk = (slot == 0U) ? EPASS_NAND_SLOT_A_START : EPASS_NAND_SLOT_B_START;
    char lbl[48];
    snprintf(lbl, sizeof(lbl), "槽位 %c (%s)", slot == 0U ? 'A' : 'B', is_epu ? "EPU" : "EPFW");

    int rc = flash_nand_from_file(path, start_blk, EPASS_NAND_SLOT_NUM_BLOCKS,
                                  fw_off, fw_len, fw_crc, lbl);
    if (rc != 0) return rc;

    bootctrl_prepare_trial(&s_st.bc, slot, EPASS_BOOTCTRL_DEFAULT_TRIES, fw_hdr.payload_crc);
    bootctrl_request_skip_bl_key(&s_st.bc);
    (void)save_bootctrl(&s_st.bc);
    refresh_state();
    return 0;
}

/* ---------- Screen & Key Helpers ---------- */
typedef enum {
    BL_KEY_NONE = 0,
    BL_KEY_UP,
    BL_KEY_DOWN,
    BL_KEY_OK,
    BL_KEY_BACK,
} bl_key_t;

static bl_key_t poll_physical_key(void)
{
    static epass_key_t last_k = EPASS_KEY_NONE;
    static bool        rep_fired = false;
    static TickType_t  rep_tick = 0;
    epass_key_t k = bsp_lradc_poll_key(s_cfg.board_rev);
    TickType_t now = xTaskGetTickCount();
    if (k == last_k) {
        if (k == EPASS_KEY_1 || k == EPASS_KEY_2) {
            TickType_t delay = rep_fired ? pdMS_TO_TICKS(110U) : pdMS_TO_TICKS(380U);
            if ((now - rep_tick) >= delay) {
                rep_fired = true;
                rep_tick = now;
                return (k == EPASS_KEY_1) ? BL_KEY_UP : BL_KEY_DOWN;
            }
        }
        return BL_KEY_NONE;
    }
    last_k = k;
    rep_fired = false;
    rep_tick = now;
    switch (k) {
    case EPASS_KEY_1: return BL_KEY_UP;
    case EPASS_KEY_2: return BL_KEY_DOWN;
    case EPASS_KEY_3: return BL_KEY_OK;
    case EPASS_KEY_4: return BL_KEY_BACK;
    default:          return BL_KEY_NONE;
    }
}

static void bl_poweroff_now(void)
{
    bl_ui_draw_message_ex("正在关机", "正在关闭系统硬件...", "拉低 PE2 电源保持引脚 (v0.6)",
                          "请等待断电或通过串口按 R 重启", BL_COL_AMBER);
    bl_usb_msc_stop();
    bsp_pwm0_set_backlight(0);
    bsp_udelay(50000);
    /* Configure PE2 as output low (board v0.6 soft-power cut; skip on B0.1) */
    if (s_cfg.board_rev != EPASS_BOARD_REV_B0_1) {
        uint32_t pe_cfg0 = SUNIV_PIO_BASE + 4U * 0x24U;
        uint32_t pe_dat  = pe_cfg0 + 0x10U;
        uint32_t cfg = REG32(pe_cfg0);
        cfg &= ~(0x7UL << 8);
        cfg |= (0x1UL << 8);
        REG32(pe_cfg0) = cfg;
        REG32(pe_dat) &= ~BIT(2);
    }
    for (;;) {
        int ch = bsp_uart0_getc_nonblock();
        if (ch == 'r' || ch == 'R' || ch == '\r' || ch == '\n') {
            bsp_wdt_reboot_now();
        }
        uint32_t z = 0;
        __asm volatile ("mcr p15, 0, %0, c7, c0, 4" :: "r"(z));
    }
}

/* ---------- Main Menu & Views ---------- */
typedef enum {
    VIEW_MAIN = 0,
    VIEW_USB_MSC,
    VIEW_MAINT,
} bl_view_t;

static bl_view_t s_view = VIEW_MAIN;
static int       s_focus = 0;
static int       s_maint_focus = 0;
static char      s_status_line[128] = "就绪：开机按住按键或执行 reboot bl 进入";

#define MAIN_ITEMS  7
#define MAINT_ITEMS 6

static void bl_persist_syscfg(void)
{
    const char *drv = s_nand_fs_ok ? "1:" : (s_sd_ok ? "0:" : NULL);
    if (drv) {
        syscfg_backend_t be = { bl_syscfg_read, bl_syscfg_write, (void *)drv };
        (void)syscfg_save(&be, &s_cfg);
    }
}

static void render_main(void)
{
    const plat_soc_info_t *soc = plat_soc_get_info();
    const int sc = bl_ui_scale();
    const int W = bl_ui_width();
    const int pad = (W >= 760) ? 28 : (12 * sc);
    const int cw = W - 2 * pad;
    bl_ui_clear(BL_COL_BG);

    char badge[24];
    snprintf(badge, sizeof(badge),
             s_cfg.board_rev == EPASS_BOARD_REV_B0_1 ? "B0.1 · %luM" : "F1C %luM",
             (unsigned long)soc->dram_mib);
    bl_ui_draw_header("ArkEPass 引导程序", badge);

    /* Hardware & A/B status card */
    bl_ui_draw_card(pad, 54 * sc, cw, 98 * sc, BL_COL_CARD, BL_COL_BORDER);
    char l1[80], l2[80], l3[80], l4[80];
    snprintf(l1, sizeof(l1), "主控: %s @ %lu MHz (%dx%d)",
             soc->soc_name, (unsigned long)(bsp_ccu_get_cpu_hz() / 1000000UL), W, bl_ui_height());
    snprintf(l2, sizeof(l2), "当前槽位: %c | 已确认: %c (seq=%lu)",
             s_st.bc.active_slot == 0U ? 'A' : 'B',
             s_st.bc.confirmed_slot == 0U ? 'A' : 'B',
             (unsigned long)s_st.bc.seq);
    snprintf(l3, sizeof(l3), "槽位 A: %.42s", s_st.slot_a_tag);
    snprintf(l4, sizeof(l4), "槽位 B: %.42s", s_st.slot_b_tag);
    bl_ui_draw_text_trans_clip(pad + 12 * sc, 60 * sc,  cw - 24 * sc, l1, BL_COL_CYAN, 1);
    bl_ui_draw_text_trans_clip(pad + 12 * sc, 82 * sc,  cw - 24 * sc, l2, BL_COL_AMBER, 1);
    bl_ui_draw_text_trans_clip(pad + 12 * sc, 104 * sc, cw - 24 * sc, l3, s_st.slot_a_ok ? BL_COL_GREEN : BL_COL_RED, 1);
    bl_ui_draw_text_trans_clip(pad + 12 * sc, 126 * sc, cw - 24 * sc, l4, s_st.slot_b_ok ? BL_COL_GREEN : BL_COL_MUTED, 1);

    static const char *const titles[MAIN_ITEMS] = {
        "1. 启动槽位 A (Slot A)",
        "2. 启动槽位 B (Slot B)",
        "3. 从 TF 卡启动系统",
        "4. USB 救砖虚拟 U 盘 (EPASS-BOOT)",
        "5. 从 TF / NAND 离线刷写更新包",
        "6. 软件进入全志 FEL 刷机模式",
        "7. 维护与显示校准工具",
    };
    const char *subs[MAIN_ITEMS] = {
        s_st.slot_a_tag,
        s_st.slot_b_tag,
        s_st.sd_tag,
        "免驱动拖入 .epu / .epfw 自动校验刷写",
        "扫描 0:/update 与 1:/update 离线升级",
        "直跳全志 BROM FEL（免拆壳按按键）",
        "主板版本 / 屏驱 / 红蓝反转 / 关机",
    };

    int y = 160 * sc;
    for (int i = 0; i < MAIN_ITEMS; i++) {
        bool sel = (i == s_focus);
        uint16_t bg  = sel ? BL_COL_CARD_SEL : BL_COL_CARD;
        uint16_t brd = sel ? BL_COL_CYAN : BL_COL_BORDER;
        bl_ui_draw_card(pad, y, cw, 52 * sc, bg, brd);
        if (sel) {
            bl_ui_fill_rect(pad, y, 5 * sc, 52 * sc, BL_COL_CYAN);
        }
        bl_ui_draw_text_trans_clip(pad + 14 * sc, y + 7 * sc,  cw - 24 * sc, titles[i], BL_COL_WHITE, 1);
        bl_ui_draw_text_trans_clip(pad + 14 * sc, y + 28 * sc, cw - 24 * sc, subs[i],   sel ? BL_COL_CYAN : BL_COL_MUTED, 1);
        y += 58 * sc;
    }

    bl_ui_draw_text_trans_clip(pad, 574 * sc, cw, s_status_line, BL_COL_AMBER, 1);
    bl_ui_draw_footer("KEY1/2: 移动   KEY3: 确认   串口: help");
    bl_ui_present();
}

static void render_usb_msc(void)
{
    const int sc = bl_ui_scale();
    const int W = bl_ui_width();
    const int pad = (W >= 760) ? 28 : (14 * sc);
    const int cw = W - 2 * pad;

    bl_ui_clear(BL_COL_BG);
    bl_ui_draw_header("USB 救砖虚拟 U 盘", "EPASS-BOOT");

    bl_ui_draw_card(pad, 66 * sc, cw, 248 * sc, BL_COL_CARD, BL_COL_CYAN);
    const int tw = cw - 28 * sc;
    bl_ui_draw_text_trans_clip(pad + 14 * sc, 78 * sc, tw, "EPASS-BOOT (10 MiB 内存盘)", BL_COL_WHITE, 2);
    bl_ui_draw_text_trans_clip(pad + 14 * sc, 114 * sc, tw,
                               bl_usb_msc_is_configured()
                                   ? "USB 状态: 已连接电脑主机"
                                   : "USB 状态: 等待连接电脑...",
                               bl_usb_msc_is_configured() ? BL_COL_GREEN : BL_COL_AMBER, 1);

    char wb[64];
    snprintf(wb, sizeof(wb), "主机写入: %lu 扇区", (unsigned long)bl_usb_msc_write_sectors());
    bl_ui_draw_text_trans_clip(pad + 14 * sc, 138 * sc, tw, wb, BL_COL_CYAN, 1);

    bl_ui_draw_text_trans_clip(pad + 14 * sc, 174 * sc, tw, "1. 使用数据线连接设备与电脑", BL_COL_WHITE, 1);
    bl_ui_draw_text_trans_clip(pad + 14 * sc, 198 * sc, tw, "2. 打开 EPASS-BOOT 磁盘（免驱动）", BL_COL_WHITE, 1);
    bl_ui_draw_text_trans_clip(pad + 14 * sc, 222 * sc, tw, "3. 复制 .epu 或 .epfw 到根目录", BL_COL_WHITE, 1);
    bl_ui_draw_text_trans_clip(pad + 14 * sc, 246 * sc, tw, "4. 自动校验、刷入非活动槽并重启！", BL_COL_GREEN, 1);

    bl_ui_draw_text_trans_clip(pad, 336 * sc, cw, s_status_line, BL_COL_AMBER, 1);
    bl_ui_draw_footer("KEY4: 取消并返回引导主菜单");
    bl_ui_present();
}

static void render_maint(void)
{
    const int sc = bl_ui_scale();
    const int W = bl_ui_width();
    const int pad = (W >= 760) ? 28 : (12 * sc);
    const int cw = W - 2 * pad;

    bl_ui_clear(BL_COL_BG);
    bl_ui_draw_header("维护与显示工具", "工具");

    char r0[80], r1[80];
    snprintf(r0, sizeof(r0), "1. 主板版本: %s（实时保存）", syscfg_board_rev_name(s_cfg.board_rev));
    snprintf(r1, sizeof(r1), "2. 屏幕驱动: %s（实时保存）", syscfg_screen_name(s_cfg.screen_type));
    const char *items[MAINT_ITEMS] = {
        r0,
        r1,
        "3. 重置首次开机硬件与新手向导",
        "4. 清空数据分区（擦除 Block 136 起）",
        "5. 重启设备",
        "6. 立即关机",
    };

    int y = 62 * sc;
    for (int i = 0; i < MAINT_ITEMS; i++) {
        bool sel = (i == s_maint_focus);
        bl_ui_draw_card(pad, y, cw, 52 * sc, sel ? BL_COL_CARD_SEL : BL_COL_CARD,
                        sel ? BL_COL_CYAN : BL_COL_BORDER);
        if (sel) bl_ui_fill_rect(pad, y, 5 * sc, 52 * sc, BL_COL_CYAN);
        bl_ui_draw_text_trans_clip(pad + 14 * sc, y + 17 * sc, cw - 24 * sc, items[i], BL_COL_WHITE, 1);
        y += 58 * sc;
    }

    bl_ui_draw_text_trans_clip(pad, 480 * sc, cw, s_status_line, BL_COL_AMBER, 1);
    bl_ui_draw_footer("KEY1/2: 移动   KEY3: 执行   KEY4: 返回");
    bl_ui_present();
}

static void render_current(void)
{
    if (s_view == VIEW_USB_MSC) render_usb_msc();
    else if (s_view == VIEW_MAINT) render_maint();
    else render_main();
}

static void enter_usb_msc_mode(void)
{
    const plat_soc_info_t *soc = plat_soc_get_info();
    char info[512];
    snprintf(info, sizeof(info),
             "ArkEPass Bootloader Stage 1.5\r\n"
             "SoC: %s (%lu MiB)\r\n"
             "Active Slot: %c | Confirmed: %c | seq=%lu\r\n"
             "Slot A: %s\r\n"
             "Slot B: %s\r\n",
             soc->soc_name, (unsigned long)soc->dram_mib,
             s_st.bc.active_slot == 0U ? 'A' : 'B',
             s_st.bc.confirmed_slot == 0U ? 'A' : 'B',
             (unsigned long)s_st.bc.seq,
             s_st.slot_a_tag, s_st.slot_b_tag);
    if (bl_usb_msc_start(info) == 0) {
        s_view = VIEW_USB_MSC;
        snprintf(s_status_line, sizeof(s_status_line), "EPASS-BOOT 已就绪，请拖入 .epu / .epfw...");
        printf("[bl] USB Rescue Drive (EPASS-BOOT, 10 MiB RAM) started!\n");
    } else {
        snprintf(s_status_line, sizeof(s_status_line), "启动 USB 救砖虚拟盘失败！");
    }
    render_current();
}

static void flash_from_update_dirs(void)
{
    static const char *const dirs[] = { "0:/update", "1:/update", "0:/", "1:/" };
    char found[160] = {0};
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]) && !found[0]; i++) {
        DIR d;
        FILINFO fno;
        if (f_opendir(&d, dirs[i]) != FR_OK) continue;
        while (f_readdir(&d, &fno) == FR_OK && fno.fname[0] != '\0') {
            if (fno.fattrib & AM_DIR) continue;
            size_t l = strlen(fno.fname);
            if ((l > 4 && strcasecmp(fno.fname + l - 4, ".epu") == 0) ||
                (l > 5 && strcasecmp(fno.fname + l - 5, ".epfw") == 0)) {
                snprintf(found, sizeof(found), "%s/%s", dirs[i], fno.fname);
                break;
            }
        }
        f_closedir(&d);
    }

    if (!found[0]) {
        snprintf(s_status_line, sizeof(s_status_line), "0:/update 与 1:/update 未发现更新包");
        render_current();
        return;
    }

    printf("[bl] Flashing discovered package: %s\n", found);
    int rc = flash_package_to_slot(found, -1);
    if (rc == 0) {
        vTaskDelay(pdMS_TO_TICKS(800));
        bsp_wdt_reboot_now();
    } else {
        snprintf(s_status_line, sizeof(s_status_line), "刷写失败 (错误码=%d)", rc);
        render_current();
    }
}

static void do_software_fel(void)
{
    printf("[bl] Jumping to Allwinner BROM FEL (0xFFFF0020)...\n");
    bl_ui_draw_message_ex("正在进入 FEL 模式", "正在跳转全志 BROM 0xFFFF0020",
                          "请在电脑使用 xfel 连接 (1F3A:EFE8)",
                          "即将进入全志 FEL 刷机模式，请勿断电", BL_COL_AMBER);
    bl_usb_msc_stop();
    vTaskDelay(pdMS_TO_TICKS(300));
    /* Shut off backlight and present solid black BEFORE cutting DEBE/TCON0 clocks
     * inside bl_jump_to_fel(), preventing white-flash / horizontal-stripe artifacts. */
    bsp_pwm0_set_backlight(0);
    bl_ui_clear(0x0000U);
    bl_ui_present();
    vTaskDelay(pdMS_TO_TICKS(50));
    bl_jump_to_fel();
}

static void handle_key(bl_key_t k)
{
    if (k == BL_KEY_NONE) return;

    if (s_view == VIEW_USB_MSC) {
        if (k == BL_KEY_BACK) {
            bl_usb_msc_stop();
            s_view = VIEW_MAIN;
            snprintf(s_status_line, sizeof(s_status_line), "已关闭 USB 救砖虚拟盘");
            render_current();
        }
        return;
    }

    if (s_view == VIEW_MAINT) {
        if (k == BL_KEY_UP) {
            s_maint_focus = (s_maint_focus + MAINT_ITEMS - 1) % MAINT_ITEMS;
            render_maint();
        } else if (k == BL_KEY_DOWN) {
            s_maint_focus = (s_maint_focus + 1) % MAINT_ITEMS;
            render_maint();
        } else if (k == BL_KEY_BACK) {
            s_view = VIEW_MAIN;
            render_main();
        } else if (k == BL_KEY_OK) {
            if (s_maint_focus == 0) {
                s_cfg.board_rev = (s_cfg.board_rev + 1U) % 4U;
                bl_persist_syscfg();
                bl_ui_reinit_display(s_cfg.board_rev, s_cfg.screen_type, s_cfg.swap_br != 0U);
                snprintf(s_status_line, sizeof(s_status_line), "已切换主板版本 -> %s（已保存）", syscfg_board_rev_name(s_cfg.board_rev));
                render_maint();
            } else if (s_maint_focus == 1) {
#ifdef EPASS_BIGSCREEN_LITE
                s_cfg.screen_type = EPASS_SCREEN_LCD10_SSD2828;
#else
                static const uint32_t k_bl_screens[4] = {
                    EPASS_SCREEN_LAOWU,
                    EPASS_SCREEN_HSD,
                    EPASS_SCREEN_BOE,
                    EPASS_SCREEN_HG4274,
                };
                uint32_t next_s = EPASS_SCREEN_LAOWU;
                uint32_t cur_s = syscfg_sanitize_screen(s_cfg.screen_type);
                for (size_t si = 0; si < 4U; si++) {
                    if (k_bl_screens[si] == cur_s) {
                        next_s = k_bl_screens[(si + 1U) % 4U];
                        break;
                    }
                }
                s_cfg.screen_type = next_s;
#endif
                s_cfg.swap_br = syscfg_default_swap_br(s_cfg.screen_type);
                bl_persist_syscfg();
                bl_ui_reinit_display(s_cfg.board_rev, s_cfg.screen_type, s_cfg.swap_br != 0U);
                snprintf(s_status_line, sizeof(s_status_line), "已切换屏驱 -> %s（已保存）", syscfg_screen_name(s_cfg.screen_type));
                render_maint();
            } else if (s_maint_focus == 2) {
                if (s_cfg.board_rev != EPASS_BOARD_REV_B0_1) {
                    s_cfg.hw_configured = 0U;
                }
                s_cfg.onboarding_done = 0U;
                s_cfg.boot_app = EPASS_BOOT_APP_NONE;
                bl_persist_syscfg();
                snprintf(s_status_line, sizeof(s_status_line),
                         s_cfg.board_rev == EPASS_BOARD_REV_B0_1
                             ? "已重置新手教程与默认应用，下次开机生效"
                             : "已重置首次引导与默认应用，下次开机生效");
                render_maint();
            } else if (s_maint_focus == 3) {
                const spinand_info_t *ni = bsp_spinand_get_info();
                uint32_t total = (ni && ni->num_blocks > EPASS_NAND_DATA_START_BLOCK)
                                     ? (ni->num_blocks - EPASS_NAND_DATA_START_BLOCK)
                                     : 0U;
                bsp_spinand_set_read_only(false);
                int ok = 0;
                for (uint32_t i = 0; i < total; i++) {
                    uint32_t blk = EPASS_NAND_DATA_START_BLOCK + i;
                    if (!bsp_spinand_is_bad_block(blk) && bsp_spinand_erase_block(blk) == 0) ok++;
                    if ((i & 31U) == 0U || i + 1U == total) {
                        bl_ui_draw_progress("正在清空数据区", "擦除 SPI-NAND 数据块...",
                                            total ? (int)(((i + 1U) * 100U) / total) : 100,
                                            "重启后系统将自动格式化全新 FAT 卷");
                    }
                }
                snprintf(s_status_line, sizeof(s_status_line), "已清空 %d 个数据块，正在重启...", ok);
                vTaskDelay(pdMS_TO_TICKS(500));
                bsp_wdt_reboot_now();
            } else if (s_maint_focus == 4) {
                bsp_wdt_reboot_now();
            } else if (s_maint_focus == 5) {
                bl_poweroff_now();
            }
        }
        return;
    }

    /* VIEW_MAIN */
    if (k == BL_KEY_UP) {
        s_focus = (s_focus + MAIN_ITEMS - 1) % MAIN_ITEMS;
        render_main();
    } else if (k == BL_KEY_DOWN) {
        s_focus = (s_focus + 1) % MAIN_ITEMS;
        render_main();
    } else if (k == BL_KEY_OK) {
        switch (s_focus) {
        case 0:
            if (!boot_nand_slot(0U)) {
                snprintf(s_status_line, sizeof(s_status_line), "槽位 A 无效或 CRC 校验失败！");
                render_main();
            }
            break;
        case 1:
            if (!boot_nand_slot(1U)) {
                snprintf(s_status_line, sizeof(s_status_line), "槽位 B 无效或 CRC 校验失败！");
                render_main();
            }
            break;
        case 2:
            if (!boot_sd_card()) {
                snprintf(s_status_line, sizeof(s_status_line), "TF 卡未检测到有效系统镜像！");
                render_main();
            }
            break;
        case 3:
            enter_usb_msc_mode();
            break;
        case 4:
            flash_from_update_dirs();
            break;
        case 5:
            do_software_fel();
            break;
        case 6:
            s_maint_focus = 0;
            s_view = VIEW_MAINT;
            render_maint();
            break;
        }
    }
}

/* ---------- UART0 Interactive Console ---------- */
static void process_cli_line(char *line)
{
    char *argv[6];
    int argc = 0;
    char *p = line;
    while (*p && argc < 6) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
        if (!*p) break;
        argv[argc++] = p;
        while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') p++;
        if (*p) *p++ = '\0';
    }
    if (argc == 0) return;

    if (strcmp(argv[0], "help") == 0) {
        printf("Bootloader commands:\n"
               "  status | boot <a|b|sd> | usb | flash <path> [a|b|bl]\n"
               "  fel | key <up|down|ok|back> | board <v0.2|v0.3|v0.5|v0.6>\n"
               "  screen <laowu|hsd|boe|hg4274|lcd10> | swap <0|1>\n"
               "  reset-hw | wipe-data | reboot | poweroff\n");
    } else if (strcmp(argv[0], "status") == 0) {
        const plat_soc_info_t *soc = plat_soc_get_info();
        printf("ArkEPass Bootloader Stage 1.5 | SoC=%s (%lu MiB) CPU=%lu MHz\n"
               "  active=Slot %c confirmed=Slot %c seq=%lu trial=%u tries=%u\n"
               "  Slot A: %s (%s)\n"
               "  Slot B: %s (%s)\n"
               "  SD: %s (%s) | NAND_FS=%d\n",
               soc->soc_name, (unsigned long)soc->dram_mib,
               (unsigned long)(bsp_ccu_get_cpu_hz() / 1000000UL),
               s_st.bc.active_slot == 0U ? 'A' : 'B',
               s_st.bc.confirmed_slot == 0U ? 'A' : 'B',
               (unsigned long)s_st.bc.seq,
               (unsigned)s_st.bc.trial_pending, (unsigned)s_st.bc.tries_left,
               s_st.slot_a_ok ? "VALID" : "INVALID", s_st.slot_a_tag,
               s_st.slot_b_ok ? "VALID" : "INVALID", s_st.slot_b_tag,
               s_st.sd_epfw_ok ? "VALID" : "NONE", s_st.sd_tag,
               s_nand_fs_ok ? 1 : 0);
    } else if (strcmp(argv[0], "boot") == 0 && argc >= 2) {
        if (strcmp(argv[1], "a") == 0)      { if (!boot_nand_slot(0U)) printf("Slot A boot failed\n"); }
        else if (strcmp(argv[1], "b") == 0) { if (!boot_nand_slot(1U)) printf("Slot B boot failed\n"); }
        else if (strcmp(argv[1], "sd") == 0){ if (!boot_sd_card())     printf("SD boot failed\n"); }
    } else if (strcmp(argv[0], "usb") == 0) {
        enter_usb_msc_mode();
    } else if (strcmp(argv[0], "flash") == 0 && argc >= 2) {
        int slot = -1;
        if (argc >= 3) {
            if (strcmp(argv[2], "a") == 0) slot = 0;
            else if (strcmp(argv[2], "b") == 0) slot = 1;
            else if (strcmp(argv[2], "bl") == 0) slot = 2;
        }
        int rc = flash_package_to_slot(argv[1], slot);
        printf("flash(%s, target=%d) rc=%d\n", argv[1], slot, rc);
        render_current();
    } else if (strcmp(argv[0], "fel") == 0) {
        do_software_fel();
    } else if (strcmp(argv[0], "key") == 0 && argc >= 2) {
        if (strcmp(argv[1], "up") == 0)        handle_key(BL_KEY_UP);
        else if (strcmp(argv[1], "down") == 0) handle_key(BL_KEY_DOWN);
        else if (strcmp(argv[1], "ok") == 0)   handle_key(BL_KEY_OK);
        else if (strcmp(argv[1], "back") == 0) handle_key(BL_KEY_BACK);
    } else if (strcmp(argv[0], "board") == 0 && argc >= 2) {
        if (strcmp(argv[1], "v0.2") == 0 || strcmp(argv[1], "0.2") == 0)      s_cfg.board_rev = EPASS_BOARD_REV_0_2;
        else if (strcmp(argv[1], "v0.3") == 0 || strcmp(argv[1], "0.3") == 0) s_cfg.board_rev = EPASS_BOARD_REV_0_3;
        else if (strcmp(argv[1], "v0.5") == 0 || strcmp(argv[1], "0.5") == 0) s_cfg.board_rev = EPASS_BOARD_REV_0_5;
        else if (strcmp(argv[1], "v0.6") == 0 || strcmp(argv[1], "0.6") == 0) s_cfg.board_rev = EPASS_BOARD_REV_0_6;
        else if (strcasecmp(argv[1], "b0.1") == 0 || strcasecmp(argv[1], "b01") == 0) {
            s_cfg.board_rev = EPASS_BOARD_REV_B0_1;
            s_cfg.screen_type = EPASS_SCREEN_LCD10_SSD2828;
            s_cfg.swap_br = syscfg_default_swap_br(s_cfg.screen_type);
        }
        else { printf("Unknown board rev: %s (use v0.2|v0.3|v0.5|v0.6|b0.1)\n", argv[1]); return; }
        bl_persist_syscfg();
        bl_ui_reinit_display(s_cfg.board_rev, s_cfg.screen_type, s_cfg.swap_br != 0U);
        printf("board_rev=%s (saved)\n", syscfg_board_rev_name(s_cfg.board_rev));
        render_current();
    } else if (strcmp(argv[0], "screen") == 0 && argc >= 2) {
        int found_s = -1;
        for (uint32_t i = 0; i < 7U; i++) {
            if (strcasecmp(argv[1], syscfg_screen_name(i)) == 0) { found_s = (int)i; break; }
        }
        if (found_s < 0) { printf("Unknown screen: %s\n", argv[1]); return; }
        s_cfg.screen_type = (uint32_t)found_s;
        s_cfg.swap_br = syscfg_default_swap_br(s_cfg.screen_type);
        bl_persist_syscfg();
        bl_ui_reinit_display(s_cfg.board_rev, s_cfg.screen_type, s_cfg.swap_br != 0U);
        printf("screen=%s swap_br=%lu (saved)\n", syscfg_screen_name(s_cfg.screen_type), (unsigned long)s_cfg.swap_br);
        render_current();
    } else if (strcmp(argv[0], "swap") == 0 && argc >= 2) {
        s_cfg.swap_br = (atoi(argv[1]) != 0) ? 1U : 0U;
        bl_persist_syscfg();
        bl_ui_set_swap_br(s_cfg.swap_br != 0U);
        printf("swap_br=%lu (saved)\n", (unsigned long)s_cfg.swap_br);
        render_current();
    } else if (strcmp(argv[0], "shot") == 0) {
        const char *spath = (argc >= 2) ? argv[1] : "1:/bl_shot.bmp";
        int fw = 0, fh = 0;
        const uint16_t *fb = bl_ui_get_fb(&fw, &fh);
        FIL f;
        if (!fb || fw <= 0 || fh <= 0 || f_open(&f, spath, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK) {
            printf("shot failed (%s)\n", spath);
            return;
        }
        uint32_t row_sz = ((uint32_t)fw * 3U + 3U) & ~3U;
        uint32_t img_sz = row_sz * (uint32_t)fh;
        uint32_t fsz = 54U + img_sz;
        uint8_t hdr[54] = {0};
        hdr[0] = 'B'; hdr[1] = 'M';
        hdr[2] = (uint8_t)fsz; hdr[3] = (uint8_t)(fsz >> 8); hdr[4] = (uint8_t)(fsz >> 16); hdr[5] = (uint8_t)(fsz >> 24);
        hdr[10] = 54U; hdr[14] = 40U;
        hdr[18] = (uint8_t)fw; hdr[19] = (uint8_t)(fw >> 8);
        hdr[22] = (uint8_t)fh; hdr[23] = (uint8_t)(fh >> 8);
        hdr[26] = 1U; hdr[28] = 24U;
        hdr[34] = (uint8_t)img_sz; hdr[35] = (uint8_t)(img_sz >> 8); hdr[36] = (uint8_t)(img_sz >> 16); hdr[37] = (uint8_t)(img_sz >> 24);
        UINT bw = 0;
        (void)f_write(&f, hdr, 54U, &bw);
        uint8_t *row = (uint8_t *)malloc(row_sz);
        if (row) {
            memset(row, 0, row_sz);
            for (int y = fh - 1; y >= 0; y--) {
                const uint16_t *src = fb + y * fw;
                for (int x = 0; x < fw; x++) {
                    uint16_t p = src[x];
                    uint8_t r = (uint8_t)(((p >> 11) & 0x1FU) * 255U / 31U);
                    uint8_t g = (uint8_t)(((p >> 5)  & 0x3FU) * 255U / 63U);
                    uint8_t b = (uint8_t)((p & 0x1FU) * 255U / 31U);
                    row[x * 3 + 0] = b;
                    row[x * 3 + 1] = g;
                    row[x * 3 + 2] = r;
                }
                (void)f_write(&f, row, (UINT)row_sz, &bw);
            }
            free(row);
        }
        f_close(&f);
        printf("shot saved -> %s (%dx%d, %lu B)\n", spath, fw, fh, (unsigned long)fsz);
    } else if (strcmp(argv[0], "reboot") == 0) {
        bsp_wdt_reboot_now();
    } else if (strcmp(argv[0], "poweroff") == 0) {
        bl_poweroff_now();
    } else {
        printf("Unknown command: %s (type 'help')\n", argv[0]);
    }
}

static void bl_task(void *arg)
{
    (void)arg;
    char cli_buf[160];
    size_t cli_len = 0U;
    uint32_t last_usb_ui_ms = 0U;
    bool usb_ui_tracked = false;
    bool last_usb_cfg = false;
    uint32_t last_usb_sec = 0U;

    printf("\n============================================\n");
    printf("  ArkEPass Standalone Bootloader (Stage 1.5)\n");
    printf("============================================\n");

    if (s_rfj_pending) {
        s_rfj_pending = false;
        printf("[RFJ] RAM-Assisted High-Speed FEL Flash Job detected (flags=0x%lx size=%lu B)\n",
               (unsigned long)s_rfj.flags, (unsigned long)s_rfj.epu_size);
        int rrc = bl_execute_ramflash_job(&s_rfj);
        if (rrc == 0 && (s_rfj.flags & EPASS_RAMFLASH_FLAG_AUTO_REBOOT)) {
            vTaskDelay(pdMS_TO_TICKS(500));
            bsp_wdt_reboot_now();
        }
        refresh_state();
        if (rrc != 0) {
            snprintf(s_status_line, sizeof(s_status_line), "极速烧录出错 (错误码=%d)", rrc);
            vTaskDelay(pdMS_TO_TICKS(2500));
        }
    }

    printf("bl> ");

    render_main();

    for (;;) {
        /* 1. Physical keys */
        bl_key_t k = poll_physical_key();
        if (k != BL_KEY_NONE) {
            handle_key(k);
        }

        /* 2. UART0 non-blocking console */
        int ch;
        while ((ch = bsp_uart0_getc_nonblock()) >= 0) {
            if (ch == '\r' || ch == '\n') {
                bsp_uart0_puts("\n");
                cli_buf[cli_len] = '\0';
                process_cli_line(cli_buf);
                cli_len = 0U;
                printf("bl> ");
            } else if ((ch == '\b' || ch == 0x7F) && cli_len > 0U) {
                cli_len--;
                bsp_uart0_puts("\b \b");
            } else if (ch >= 0x20 && ch < 0x7F && cli_len + 1U < sizeof(cli_buf)) {
                cli_buf[cli_len++] = (char)ch;
                bsp_uart0_putc((char)ch);
            }
        }

        /* 3. USB Rescue Drive drag-and-drop monitor */
        if (s_view == VIEW_USB_MSC) {
            uint32_t now_ms = (uint32_t)(bsp_timer_get_us64() / 1000ULL);
            bool cur_cfg = bl_usb_msc_is_configured();
            uint32_t cur_sec = bl_usb_msc_write_sectors();
            if (!usb_ui_tracked) {
                usb_ui_tracked = true;
                last_usb_cfg = cur_cfg;
                last_usb_sec = cur_sec;
                last_usb_ui_ms = now_ms;
            } else if ((cur_cfg != last_usb_cfg || cur_sec != last_usb_sec) &&
                       (now_ms - last_usb_ui_ms >= 250U)) {
                last_usb_ui_ms = now_ms;
                last_usb_cfg = cur_cfg;
                last_usb_sec = cur_sec;
                render_usb_msc();
            }
            if (bl_usb_msc_write_sectors() > 128U && bl_usb_msc_idle_ms() >= 1500U) {
                char img_path[160];
                uint32_t img_bytes = 0U;
                if (bl_usb_msc_find_uploaded_image(img_path, sizeof(img_path), &img_bytes)) {
                    printf("[bl] USB Rescue Drive detected %s (%lu B) -> flashing!\n",
                           img_path, (unsigned long)img_bytes);
                    bl_usb_msc_stop();
                    int rc = flash_package_to_slot(img_path, -1);
                    if (rc == 0) {
                        vTaskDelay(pdMS_TO_TICKS(800));
                        bsp_wdt_reboot_now();
                    } else {
                        snprintf(s_status_line, sizeof(s_status_line), "USB 固件包无效或刷写出错 (错误码=%d)", rc);
                        s_view = VIEW_MAIN;
                        render_main();
                    }
                } else {
                    bl_usb_msc_reset_write_stats();
                }
            }
        } else {
            usb_ui_tracked = false;
        }

        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

int main(void)
{
    bsp_ccu_init();
    bsp_dram_qos_init();
    bsp_timer_init_highres();
    bsp_intc_init();
    bsp_uart0_init(115200);
    plat_soc_init();

    (void)bsp_spinand_init(false);

    /* Detect RAM-Assisted High-Speed FEL Flash Job ("RFJ1" @ 0x80F00000) */
    epass_ramflash_job_t *raw_rfj =
        (epass_ramflash_job_t *)(uintptr_t)EPASS_RAMFLASH_JOB_ADDR;
    if (ramflash_job_is_valid(raw_rfj)) {
        s_rfj = *raw_rfj;
        raw_rfj->magic = 0U; /* Consume one-shot RAM job */
        s_rfj_pending = true;
        syscfg_defaults(&s_cfg);
        if (!(s_rfj.flags & EPASS_RAMFLASH_FLAG_ERASE_ALL)) {
            mount_storage_and_cfg();
        }
        if (s_rfj.flags & EPASS_RAMFLASH_FLAG_PRECONFIG) {
            if (s_rfj.board_rev <= EPASS_BOARD_REV_B0_1) s_cfg.board_rev = s_rfj.board_rev;
            if (s_rfj.screen_type <= EPASS_SCREEN_LCD10_SSD2828) s_cfg.screen_type = s_rfj.screen_type;
            s_cfg.swap_br = s_rfj.swap_br ? 1U : 0U;
        }
    } else {
        mount_storage_and_cfg();
    }
    if (!s_cfg.hw_configured && bsp_disp_probe_ssd2828()) {
        printf("[bl] Auto-detected ArkEPass B0.1 (SSD2828 0x2828, LCD10 800x1280)\n");
        s_cfg.board_rev = EPASS_BOARD_REV_B0_1;
        s_cfg.screen_type = EPASS_SCREEN_LCD10_SSD2828;
        s_cfg.swap_br = syscfg_default_swap_br(EPASS_SCREEN_LCD10_SSD2828);
        s_cfg.usb_mode = 5U; /* USB_SVC_MODE_EPASS */
        s_cfg.hw_configured = 1U;
        s_cfg.onboarding_done = 1U;
    }
    refresh_state();
    bsp_lradc_init();
    bl_ui_init(s_cfg.board_rev, s_cfg.screen_type, s_cfg.swap_br != 0U);

    xTaskCreate(bl_task, "bl_main", 4096, NULL, 3, NULL);
    vTaskStartScheduler();
    bsp_panic("scheduler returned");
    return 0;
}
