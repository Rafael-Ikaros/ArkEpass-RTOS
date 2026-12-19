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
    snprintf(path, sizeof(path), "%s/epass_cfg_%c.bin", drv, slot == 0 ? 'a' : 'b');
    if (f_open(&fil, path, FA_READ) != FR_OK) return -1;
    FRESULT fr = f_read(&fil, buf, (UINT)len, &br);
    f_close(&fil);
    return (fr == FR_OK && br == len) ? 0 : -1;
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
        snprintf(s_st.slot_a_tag, sizeof(s_st.slot_a_tag), "EMPTY / INVALID");
    }
    if (probe_nand_region_hdr(EPASS_NAND_SLOT_B_START, EPASS_NAND_SLOT_NUM_BLOCKS, soc->soc_id, &hb)) {
        s_st.slot_b_ok = true;
        snprintf(s_st.slot_b_tag, sizeof(s_st.slot_b_tag), "%s", hb.build_tag);
    } else {
        snprintf(s_st.slot_b_tag, sizeof(s_st.slot_b_tag), "EMPTY / INVALID");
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
        snprintf(s_st.sd_tag, sizeof(s_st.sd_tag), bsp_mmc_is_present() ? "NO EPFW ON SD" : "NO TF CARD");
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
    snprintf(sub, sizeof(sub), "Loading Slot %c...", slot == 0U ? 'A' : 'B');
    bl_ui_draw_progress("CHAINLOAD", sub, 0, hdr.build_tag);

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
            bl_ui_draw_progress("CHAINLOAD", sub, pct, hdr.build_tag);
        }
    }

    bl_ui_draw_progress("CHAINLOAD", "Verifying CRC32...", 95, hdr.build_tag);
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

    bl_ui_draw_progress("CHAINLOAD", "Loading TF/SD Card...", 10, hdr.build_tag);
    uint64_t t0 = bsp_timer_get_us64();
    uint8_t *dst = (uint8_t *)(uintptr_t)hdr.load_addr;
    uint32_t first = 512U - sizeof(hdr);
    if (first > hdr.payload_len) first = hdr.payload_len;
    memcpy(dst, sec0 + sizeof(hdr), first);

    uint32_t copied = first;
    uint32_t lba = EPASS_SD_FW_SECTOR + 1U;
    while (copied < hdr.payload_len) {
        uint32_t rem = hdr.payload_len - copied;
        uint32_t blks = (rem + 511U) / 512U;
        if (blks > 64U) blks = 64U;
        if (rem >= blks * 512U) {
            if (bsp_mmc_read_blocks(lba, blks, dst + copied) != 0) return false;
            copied += blks * 512U;
            lba += blks;
        } else {
            if (bsp_mmc_read_blocks(lba, 1U, sec0) != 0) return false;
            memcpy(dst + copied, sec0, rem);
            copied += rem;
            lba++;
        }
    }

    uint32_t got = crc32_update(0xFFFFFFFFUL, dst, hdr.payload_len) ^ 0xFFFFFFFFUL;
    if (got != hdr.payload_crc) return false;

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
    bl_ui_draw_progress("VERIFYING PACKAGE", label, 5, "Checking CRC32 before NAND erase...");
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
            bl_ui_draw_progress("FLASHING SPI-NAND", label, pct, path);
        }
    }
    f_close(&fil);

    /* Pass 3: Full SPI-NAND readback CRC32 verification */
    bl_ui_draw_progress("VERIFYING NAND", label, 85, "Reading back written pages...");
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

    bl_ui_draw_progress("FLASH COMPLETE", label, 100, "CRC32 readback 100% PASS!");
    printf("[bl] Flashed %s -> blk %lu (%lu B, crc=0x%08lx) OK!\n",
           label, (unsigned long)start_blk, (unsigned long)total_len, (unsigned long)rb_crc);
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
                                    fw_off, fw_len, fw_crc, "Bootloader (Blocks 4..7)");
    }

    uint8_t slot = (target_slot < 0) ? (uint8_t)((s_st.bc.active_slot ^ 1U) & 1U) : (uint8_t)(target_slot & 1U);
    if (!s_st.slot_a_ok && target_slot < 0) slot = 0U;
    uint32_t start_blk = (slot == 0U) ? EPASS_NAND_SLOT_A_START : EPASS_NAND_SLOT_B_START;
    char lbl[48];
    snprintf(lbl, sizeof(lbl), "Slot %c (%s)", slot == 0U ? 'A' : 'B', is_epu ? "EPU" : "EPFW");

    int rc = flash_nand_from_file(path, start_blk, EPASS_NAND_SLOT_NUM_BLOCKS,
                                  fw_off, fw_len, fw_crc, lbl);
    if (rc != 0) return rc;

    bootctrl_prepare_trial(&s_st.bc, slot, EPASS_BOOTCTRL_DEFAULT_TRIES, fw_hdr.payload_crc);
    s_st.bc.boot_mode = EPASS_BOOT_MODE_NORMAL;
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
    epass_key_t k = bsp_lradc_poll_key(s_cfg.board_rev);
    if (k == last_k) return BL_KEY_NONE;
    last_k = k;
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
    bl_ui_draw_message("POWER OFF", "Shutting down hardware...", "Pulling PE2 low (v0.6)", BL_COL_AMBER);
    bl_usb_msc_stop();
    bsp_pwm0_set_backlight(0);
    bsp_udelay(50000);
    /* Configure PE2 as output low (board v0.6 soft-power cut) */
    uint32_t pe_cfg0 = SUNIV_PIO_BASE + 4U * 0x24U;
    uint32_t pe_dat  = pe_cfg0 + 0x10U;
    uint32_t cfg = REG32(pe_cfg0);
    cfg &= ~(0x7UL << 8);
    cfg |= (0x1UL << 8);
    REG32(pe_cfg0) = cfg;
    REG32(pe_dat) &= ~BIT(2);
    for (;;) {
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
static char      s_status_line[80] = "Ready. Hold key at boot or 'reboot bl'.";

#define MAIN_ITEMS  7
#define MAINT_ITEMS 6

static void render_main(void)
{
    const plat_soc_info_t *soc = plat_soc_get_info();
    bl_ui_clear(BL_COL_BG);

    char badge[24];
    snprintf(badge, sizeof(badge), "F1C %luM", (unsigned long)soc->dram_mib);
    bl_ui_draw_header("ARKEPASS BOOTLOADER", badge);

    /* Hardware & A/B status card */
    bl_ui_draw_card(12, 56, 336, 98, BL_COL_CARD, BL_COL_BORDER);
    char l1[64], l2[64], l3[64], l4[64];
    snprintf(l1, sizeof(l1), "SoC: %s @ %lu MHz",
             soc->soc_name, (unsigned long)(bsp_ccu_get_cpu_hz() / 1000000UL));
    snprintf(l2, sizeof(l2), "Active: Slot %c | Confirmed: Slot %c (seq=%lu)",
             s_st.bc.active_slot == 0U ? 'A' : 'B',
             s_st.bc.confirmed_slot == 0U ? 'A' : 'B',
             (unsigned long)s_st.bc.seq);
    snprintf(l3, sizeof(l3), "Slot A: %.34s", s_st.slot_a_tag);
    snprintf(l4, sizeof(l4), "Slot B: %.34s", s_st.slot_b_tag);
    bl_ui_draw_text_trans(22, 66,  l1, BL_COL_CYAN, 1);
    bl_ui_draw_text_trans(22, 84,  l2, BL_COL_AMBER, 1);
    bl_ui_draw_text_trans(22, 106, l3, s_st.slot_a_ok ? BL_COL_GREEN : BL_COL_RED, 1);
    bl_ui_draw_text_trans(22, 124, l4, s_st.slot_b_ok ? BL_COL_GREEN : BL_COL_MUTED, 1);

    static const char *const titles[MAIN_ITEMS] = {
        "1. Boot Slot A",
        "2. Boot Slot B",
        "3. Boot TF / SD Card",
        "4. USB Rescue Drive (EPASS-BOOT)",
        "5. Flash from TF / NAND update/",
        "6. Enter Allwinner FEL Mode",
        "7. Maintenance & Display Tools",
    };
    const char *subs[MAIN_ITEMS] = {
        s_st.slot_a_tag,
        s_st.slot_b_tag,
        s_st.sd_tag,
        "Drag-and-drop .epu/.epfw (Zero driver!)",
        "Scan 0:/update & 1:/update offline",
        "Software BROM FEL jump (No button needed)",
        "Screen / SwapBR / Reset Wizard / Power",
    };

    int y = 164;
    for (int i = 0; i < MAIN_ITEMS; i++) {
        bool sel = (i == s_focus);
        uint16_t bg  = sel ? BL_COL_CARD_SEL : BL_COL_CARD;
        uint16_t brd = sel ? BL_COL_CYAN : BL_COL_BORDER;
        bl_ui_draw_card(12, y, 336, 54, bg, brd);
        if (sel) {
            bl_ui_fill_rect(12, y, 5, 54, BL_COL_CYAN);
        }
        bl_ui_draw_text_trans(24, y + 10, titles[i], sel ? BL_COL_WHITE : BL_COL_WHITE, 1);
        bl_ui_draw_text_trans(24, y + 29, subs[i],   sel ? BL_COL_CYAN : BL_COL_MUTED, 1);
        y += 60;
    }

    bl_ui_draw_text_trans(14, 588, s_status_line, BL_COL_AMBER, 1);
    bl_ui_draw_footer("KEY1/2: Move  KEY3: Select  UART0: 'help'");
    bl_ui_present();
}

static void render_usb_msc(void)
{
    bl_ui_clear(BL_COL_BG);
    bl_ui_draw_header("USB RESCUE DRIVE", "EPASS-BOOT");

    bl_ui_draw_card(14, 70, 332, 230, BL_COL_CARD, BL_COL_CYAN);
    bl_ui_draw_text_trans(26, 86, "EPASS-BOOT (10 MiB RAM)", BL_COL_WHITE, 2);
    bl_ui_draw_text_trans(26, 120,
                          bl_usb_msc_is_configured()
                              ? "USB Status: CONNECTED TO HOST"
                              : "USB Status: Waiting for PC connection...",
                          bl_usb_msc_is_configured() ? BL_COL_GREEN : BL_COL_AMBER, 1);

    char wb[64];
    snprintf(wb, sizeof(wb), "Host writes: %lu sectors", (unsigned long)bl_usb_msc_write_sectors());
    bl_ui_draw_text_trans(26, 146, wb, BL_COL_CYAN, 1);

    bl_ui_draw_text_trans(26, 182, "1. Connect USB cable to your PC.", BL_COL_WHITE, 1);
    bl_ui_draw_text_trans(26, 202, "2. Open drive 'EPASS-BOOT' (No driver).", BL_COL_WHITE, 1);
    bl_ui_draw_text_trans(26, 222, "3. Copy .epu or .epfw into the drive.", BL_COL_WHITE, 1);
    bl_ui_draw_text_trans(26, 242, "4. Auto-verify, flash & reboot!", BL_COL_GREEN, 1);

    bl_ui_draw_text_trans(18, 330, s_status_line, BL_COL_AMBER, 1);
    bl_ui_draw_footer("KEY4: Cancel & return to Bootloader menu");
    bl_ui_present();
}

static void render_maint(void)
{
    bl_ui_clear(BL_COL_BG);
    bl_ui_draw_header("MAINTENANCE", "TOOLS");

    char r0[64], r1[64];
    snprintf(r0, sizeof(r0), "1. Screen Driver: %s (Live)", syscfg_screen_name(s_cfg.screen_type));
    snprintf(r1, sizeof(r1), "2. Swap Red/Blue: %s (Live)", s_cfg.swap_br ? "ON" : "OFF");
    const char *items[MAINT_ITEMS] = {
        r0,
        r1,
        "3. Reset First-Boot Hardware Wizard",
        "4. Wipe Data Volume (Erase Block 136)",
        "5. Reboot System",
        "6. Power Off (PE2)",
    };

    int y = 76;
    for (int i = 0; i < MAINT_ITEMS; i++) {
        bool sel = (i == s_maint_focus);
        bl_ui_draw_card(12, y, 336, 56, sel ? BL_COL_CARD_SEL : BL_COL_CARD,
                        sel ? BL_COL_CYAN : BL_COL_BORDER);
        if (sel) bl_ui_fill_rect(12, y, 5, 56, BL_COL_CYAN);
        bl_ui_draw_text_trans(24, y + 22, items[i], BL_COL_WHITE, 1);
        y += 64;
    }

    bl_ui_draw_text_trans(14, 480, s_status_line, BL_COL_AMBER, 1);
    bl_ui_draw_footer("KEY1/2: Move  KEY3: Execute  KEY4: Back");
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
        snprintf(s_status_line, sizeof(s_status_line), "USB EPASS-BOOT active. Waiting for .epu/.epfw...");
        printf("[bl] USB Rescue Drive (EPASS-BOOT, 10 MiB RAM) started!\n");
    } else {
        snprintf(s_status_line, sizeof(s_status_line), "Failed to start USB MSC rescue drive!");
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
        snprintf(s_status_line, sizeof(s_status_line), "No .epu/.epfw found in 0:/update or 1:/update");
        render_current();
        return;
    }

    printf("[bl] Flashing discovered package: %s\n", found);
    int rc = flash_package_to_slot(found, -1);
    if (rc == 0) {
        vTaskDelay(pdMS_TO_TICKS(800));
        bsp_wdt_reboot_now();
    } else {
        snprintf(s_status_line, sizeof(s_status_line), "Flash failed (rc=%d)", rc);
        render_current();
    }
}

static void do_software_fel(void)
{
    printf("[bl] Jumping to Allwinner BROM FEL (0xFFFF0020)...\n");
    bl_ui_draw_message("ENTERING FEL MODE", "Jumping to BROM 0xFFFF0020", "Connect xfel on PC (1F3A:EFE8)", BL_COL_AMBER);
    bl_usb_msc_stop();
    vTaskDelay(pdMS_TO_TICKS(250));
    bl_jump_to_fel();
}

static void handle_key(bl_key_t k)
{
    if (k == BL_KEY_NONE) return;

    if (s_view == VIEW_USB_MSC) {
        if (k == BL_KEY_BACK) {
            bl_usb_msc_stop();
            s_view = VIEW_MAIN;
            snprintf(s_status_line, sizeof(s_status_line), "USB Rescue Drive stopped.");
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
                s_cfg.screen_type = (s_cfg.screen_type + 1U) % 6U;
                bl_ui_reinit_display(s_cfg.board_rev, s_cfg.screen_type, s_cfg.swap_br != 0U);
                snprintf(s_status_line, sizeof(s_status_line), "Switched screen -> %s", syscfg_screen_name(s_cfg.screen_type));
                render_maint();
            } else if (s_maint_focus == 1) {
                s_cfg.swap_br = s_cfg.swap_br ? 0U : 1U;
                bl_ui_set_swap_br(s_cfg.swap_br != 0U);
                snprintf(s_status_line, sizeof(s_status_line), "SwapBR -> %s", s_cfg.swap_br ? "ON" : "OFF");
                render_maint();
            } else if (s_maint_focus == 2) {
                s_cfg.hw_configured = 0U;
                s_cfg.onboarding_done = 0U;
                const char *drv = s_nand_fs_ok ? "1:" : (s_sd_ok ? "0:" : NULL);
                if (drv) {
                    syscfg_backend_t be = { bl_syscfg_read, bl_syscfg_write, (void *)drv };
                    (void)syscfg_save(&be, &s_cfg);
                }
                snprintf(s_status_line, sizeof(s_status_line), "First-boot wizard armed for next RTOS boot!");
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
                        bl_ui_draw_progress("WIPING DATA", "Erasing SPI-NAND Data...",
                                            total ? (int)(((i + 1U) * 100U) / total) : 100,
                                            "RTOS will auto-format clean FAT on reboot");
                    }
                }
                snprintf(s_status_line, sizeof(s_status_line), "Data volume wiped (%d blocks). Rebooting...", ok);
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
                snprintf(s_status_line, sizeof(s_status_line), "Slot A invalid or CRC failed!");
                render_main();
            }
            break;
        case 1:
            if (!boot_nand_slot(1U)) {
                snprintf(s_status_line, sizeof(s_status_line), "Slot B invalid or CRC failed!");
                render_main();
            }
            break;
        case 2:
            if (!boot_sd_card()) {
                snprintf(s_status_line, sizeof(s_status_line), "No valid EPFW found on TF/SD card!");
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
               "  fel | key <up|down|ok|back> | screen <name> | swap <0|1>\n"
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
    } else if (strcmp(argv[0], "swap") == 0 && argc >= 2) {
        s_cfg.swap_br = (atoi(argv[1]) != 0) ? 1U : 0U;
        bl_ui_set_swap_br(s_cfg.swap_br != 0U);
        printf("swap_br=%lu\n", (unsigned long)s_cfg.swap_br);
        render_current();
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

    printf("\n============================================\n");
    printf("  ArkEPass Standalone Bootloader (Stage 1.5)\n");
    printf("============================================\n");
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
            if (now_ms - last_usb_ui_ms >= 500U) {
                last_usb_ui_ms = now_ms;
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
                        snprintf(s_status_line, sizeof(s_status_line), "USB image invalid or flash err (rc=%d)", rc);
                        s_view = VIEW_MAIN;
                        render_main();
                    }
                } else {
                    bl_usb_msc_reset_write_stats();
                }
            }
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
    mount_storage_and_cfg();
    refresh_state();
    bsp_lradc_init();
    bl_ui_init(s_cfg.board_rev, s_cfg.screen_type, s_cfg.swap_br != 0U);

    xTaskCreate(bl_task, "bl_main", 4096, NULL, 3, NULL);
    vTaskStartScheduler();
    bsp_panic("scheduler returned");
    return 0;
}
