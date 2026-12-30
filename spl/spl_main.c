#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "bootctrl.h"
#include "bsp_ccu.h"
#include "bsp_mmc.h"
#include "bsp_spinand.h"
#include "bsp_timer.h"
#include "bsp_wdt.h"
#include "epass_fw_header.h"
#include "suniv_regs.h"

extern uint32_t spl_dram_init(void);
extern uint32_t spl_dram_get_clk_mhz(void);
extern void spl_jump_to(uint32_t addr);

/* ---------- Lightweight polling UART0 (PE0=RX, PE1=TX, mux 5) ---------- */
#define UART0_RBR (SUNIV_UART0_BASE + 0x00UL)
#define UART0_THR (SUNIV_UART0_BASE + 0x00UL)
#define UART0_DLL (SUNIV_UART0_BASE + 0x00UL)
#define UART0_DLH (SUNIV_UART0_BASE + 0x04UL)
#define UART0_FCR (SUNIV_UART0_BASE + 0x08UL)
#define UART0_LCR (SUNIV_UART0_BASE + 0x0CUL)
#define UART0_LSR (SUNIV_UART0_BASE + 0x14UL)

static void spl_uart0_init(void)
{
    uint32_t pe_cfg0 = SUNIV_PIO_BASE + 4U * 0x24U;
    uint32_t v = REG32(pe_cfg0);
    v &= ~0xFFUL;
    v |= (5UL << 0) | (5UL << 4);
    REG32(pe_cfg0) = v;

    REG32(SUNIV_CCU_BASE + 0x068UL) |= BIT(20);
    REG32(SUNIV_CCU_BASE + 0x2D0UL) |= BIT(20);

    uint32_t apb = bsp_ccu_get_apb_hz();
    uint32_t div = (apb + (115200U * 8U)) / (115200U * 16U);

    REG32(UART0_LCR) = 0x83U;
    REG32(UART0_DLL) = div & 0xFFU;
    REG32(UART0_DLH) = (div >> 8) & 0xFFU;
    REG32(UART0_LCR) = 0x03U;
    REG32(UART0_FCR) = 0x07U;
}

static void spl_putc(char c)
{
    if (c == '\n') {
        while (!(REG32(UART0_LSR) & BIT(5))) {}
        REG32(UART0_THR) = '\r';
    }
    while (!(REG32(UART0_LSR) & BIT(5))) {}
    REG32(UART0_THR) = (uint8_t)c;
}

static void spl_puts(const char *s)
{
    while (*s) {
        spl_putc(*s++);
    }
}

static void spl_putdec(uint32_t v)
{
    char buf[12];
    int i = 0;
    if (v == 0U) {
        spl_putc('0');
        return;
    }
    while (v > 0U && i < 11) {
        buf[i++] = (char)('0' + (v % 10U));
        v /= 10U;
    }
    while (i > 0) {
        spl_putc(buf[--i]);
    }
}

static void spl_puthex(uint32_t v)
{
    static const char hx[] = "0123456789abcdef";
    spl_puts("0x");
    for (int i = 28; i >= 0; i -= 4) {
        spl_putc(hx[(v >> i) & 0xFU]);
    }
}

/* ---------- Fast 256-entry IEEE CRC32 for multi-MiB firmware verification ---------- */
static uint32_t s_crc_tab[256];

static void crc32_init_table(void)
{
    for (uint32_t i = 0; i < 256U; i++) {
        uint32_t c = i;
        for (int b = 0; b < 8; b++) {
            c = (c & 1U) ? (0xEDB88320UL ^ (c >> 1)) : (c >> 1);
        }
        s_crc_tab[i] = c;
    }
}

static uint32_t crc32_fast(const void *data, uint32_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t c = 0xFFFFFFFFUL;
    for (uint32_t i = 0; i < len; i++) {
        c = s_crc_tab[(c ^ p[i]) & 0xFFU] ^ (c >> 8);
    }
    return c ^ 0xFFFFFFFFUL;
}

static void write_boot_handoff(uint8_t slot, uint8_t source, bool was_trial, bool rolled_back,
                               uint32_t dram_mib, uint32_t soc_id, uint32_t load_ms,
                               uint32_t bc_seq, const char *tag)
{
    epass_boot_handoff_t *h = (epass_boot_handoff_t *)(uintptr_t)EPASS_BOOT_HANDOFF_ADDR;
    memset(h, 0, sizeof(*h));
    h->booted_slot  = slot;
    h->boot_source  = source;
    h->was_trial    = was_trial ? 1U : 0U;
    h->rolled_back  = rolled_back ? 1U : 0U;
    h->dram_mib     = dram_mib;
    h->soc_id       = soc_id;
    h->spl_load_ms  = load_ms;
    h->bootctrl_seq = bc_seq;
    if (tag) {
        size_t i = 0;
        for (; i < sizeof(h->build_tag) - 1U && tag[i] != '\0'; i++) {
            h->build_tag[i] = tag[i];
        }
        h->build_tag[i] = '\0';
    }
    boot_handoff_seal(h);
}

/* ---------- Boot source 1: TF Card (MMC0: Sector 128 RTOS / Sector 20480 BL) ---------- */
static bool load_sd_epfw(uint32_t start_sector, const char *name, uint32_t soc_id,
                         epass_fw_hdr_t *hdr_out, uint32_t *dt_ms_out)
{
    static uint8_t sec0[512];
    if (!bsp_mmc_is_present() && bsp_mmc_init() != 0) {
        return false;
    }
    if (bsp_mmc_read_blocks(start_sector, 1U, sec0) != 0) {
        return false;
    }
    epass_fw_hdr_t hdr;
    memcpy(&hdr, sec0, sizeof(hdr));
    if (!epfw_header_is_valid(&hdr, soc_id)) {
        return false;
    }

    spl_puts("[SPL] SD ");
    spl_puts(name);
    spl_puts(" EPFW: ");
    spl_putdec(hdr.payload_len);
    spl_puts(" B -> ");
    spl_puthex(hdr.load_addr);
    spl_puts("\n");

    uint64_t t0 = bsp_timer_get_us64();
    uint8_t *dst = (uint8_t *)(uintptr_t)hdr.load_addr;
    uint32_t first_copy = 512U - sizeof(hdr);
    if (first_copy > hdr.payload_len) {
        first_copy = hdr.payload_len;
    }
    memcpy(dst, sec0 + sizeof(hdr), first_copy);

    uint32_t copied = first_copy;
    uint32_t lba = start_sector + 1U;
    while (copied < hdr.payload_len) {
        uint32_t rem = hdr.payload_len - copied;
        if (rem >= 512U) {
            uint32_t blks = rem / 512U;
            if (blks > 64U) blks = 64U;
            if (bsp_mmc_read_blocks(lba, blks, dst + copied) != 0) {
                spl_puts("[SPL] SD read err\n");
                return false;
            }
            copied += blks * 512U;
            lba += blks;
        } else {
            if (bsp_mmc_read_blocks(lba, 1U, sec0) != 0) {
                spl_puts("[SPL] SD tail read err\n");
                return false;
            }
            memcpy(dst + copied, sec0, rem);
            copied += rem;
            lba++;
        }
    }

    uint32_t got_crc = crc32_fast(dst, hdr.payload_len);
    if (got_crc != hdr.payload_crc) {
        spl_puts("[SPL] SD CRC mismatch\n");
        return false;
    }

    *dt_ms_out = (uint32_t)((bsp_timer_get_us64() - t0) / 1000ULL);
    *hdr_out = hdr;
    return true;
}

static bool try_boot_sd(uint32_t dram_mib, uint32_t soc_id, uint32_t *entry_out)
{
    epass_fw_hdr_t hdr;
    uint32_t dt_ms = 0U;
    if (!load_sd_epfw(EPASS_SD_FW_SECTOR, "RTOS", soc_id, &hdr, &dt_ms)) {
        return false;
    }
    spl_puts("[SPL] SD RTOS loaded & CRC OK in ");
    spl_putdec(dt_ms);
    spl_puts(" ms -> jumping to ");
    spl_puthex(hdr.entry_addr);
    spl_puts("\n");
    write_boot_handoff(0U, EPASS_BOOT_SRC_SD, false, false,
                       dram_mib, soc_id, dt_ms, 0U, hdr.build_tag);
    *entry_out = hdr.entry_addr;
    return true;
}

static bool try_boot_sd_bootloader(uint32_t dram_mib, uint32_t soc_id, uint32_t *entry_out)
{
    epass_fw_hdr_t hdr;
    uint32_t dt_ms = 0U;
    if (!load_sd_epfw(EPASS_SD_BL_SECTOR, "Bootloader", soc_id, &hdr, &dt_ms)) {
        return false;
    }
    spl_puts("[SPL] SD Bootloader loaded in ");
    spl_putdec(dt_ms);
    spl_puts(" ms -> jumping to ");
    spl_puthex(hdr.entry_addr);
    spl_puts("\n");
    write_boot_handoff(0U, EPASS_BOOT_SRC_SD, false, false,
                       dram_mib, soc_id, dt_ms, 0U, hdr.build_tag);
    *entry_out = hdr.entry_addr;
    return true;
}

/* ---------- SPI-NAND A/B bootctrl persistence helpers ---------- */
static bool spl_read_bootctrl_bank(const spinand_info_t *info, uint32_t blk, epass_bootctrl_t *out)
{
    static uint8_t buf[64];
    if (bsp_spinand_is_bad_block(blk)) {
        return false;
    }
    if (bsp_spinand_read_page(blk * info->pages_per_block, 0U, buf, sizeof(buf), NULL) != 0) {
        return false;
    }
    memcpy(out, buf, sizeof(*out));
    return bootctrl_is_valid(out);
}

static bool spl_write_bootctrl(const spinand_info_t *info, epass_bootctrl_t *bc)
{
    static uint8_t page_buf[2048];
    int bank = bootctrl_seal_next(bc);
    uint32_t blk = (bank == 0) ? EPASS_NAND_BOOTCTRL_BLOCK_A : EPASS_NAND_BOOTCTRL_BLOCK_B;
    if (bsp_spinand_is_bad_block(blk)) {
        blk = (bank == 0) ? EPASS_NAND_BOOTCTRL_BLOCK_B : EPASS_NAND_BOOTCTRL_BLOCK_A;
        if (bsp_spinand_is_bad_block(blk)) {
            return false;
        }
    }
    memset(page_buf, 0xFF, sizeof(page_buf));
    memcpy(page_buf, bc, sizeof(*bc));

    bsp_spinand_set_read_only(false);
    int rc = bsp_spinand_erase_block(blk);
    if (rc == 0) {
        rc = bsp_spinand_program_page(blk * info->pages_per_block, 0U, page_buf, 2048U);
    }
    bsp_spinand_set_read_only(true);
    return (rc == 0);
}

/* ---------- Lightweight LRADC + UART0 Bootloader trigger check ---------- */
#define SPL_LRADC_CTRL  (SUNIV_LRADC_BASE + 0x00UL)
#define SPL_LRADC_INTC  (SUNIV_LRADC_BASE + 0x04UL)
#define SPL_LRADC_INTS  (SUNIV_LRADC_BASE + 0x08UL)
#define SPL_LRADC_DATA0 (SUNIV_LRADC_BASE + 0x0CUL)

static bool spl_is_ssd2828_b01(void)
{
    /* Non-destructive SSD2828 ID (reg 0xB0 == 0x2828) probe:
     * CSX=PE7, SDI=PE8, SCK=PE9, SDO=PE10(in), RST=PA2. Restores GPIOs if absent. */
    uint32_t save_pa_cfg = REG32(SUNIV_PIO_BASE + 0x00UL);
    uint32_t save_pa_dat = REG32(SUNIV_PIO_BASE + 0x10UL);
    uint32_t save_pe_cfg0 = REG32(SUNIV_PIO_BASE + 0x90UL);
    uint32_t save_pe_cfg1 = REG32(SUNIV_PIO_BASE + 0x94UL);
    uint32_t save_pe_dat = REG32(SUNIV_PIO_BASE + 0xA0UL);

    REG32(SUNIV_PIO_BASE + 0x00UL) = (save_pa_cfg & ~(0x7UL << 8)) | (0x1UL << 8);
    REG32(SUNIV_PIO_BASE + 0x90UL) = (save_pe_cfg0 & ~(0x7UL << 28)) | (0x1UL << 28);
    REG32(SUNIV_PIO_BASE + 0x94UL) = (save_pe_cfg1 & ~0x00000FFFUL) | (0x1UL << 0) | (0x1UL << 4);

    REG32(SUNIV_PIO_BASE + 0xA0UL) |= BIT(7) | BIT(8) | BIT(9);
    REG32(SUNIV_PIO_BASE + 0x10UL) &= ~BIT(2);
    bsp_udelay(10000);
    REG32(SUNIV_PIO_BASE + 0x10UL) |= BIT(2);
    bsp_udelay(10000);

    /* Send 0x7000B0 (24-bit reg select) */
    REG32(SUNIV_PIO_BASE + 0xA0UL) &= ~BIT(7);
    bsp_udelay(2);
    uint32_t cmd = 0x7000B0UL;
    for (int b = 23; b >= 0; b--) {
        REG32(SUNIV_PIO_BASE + 0xA0UL) &= ~BIT(9);
        if (cmd & (1UL << b)) REG32(SUNIV_PIO_BASE + 0xA0UL) |= BIT(8);
        else                  REG32(SUNIV_PIO_BASE + 0xA0UL) &= ~BIT(8);
        bsp_udelay(1);
        REG32(SUNIV_PIO_BASE + 0xA0UL) |= BIT(9);
        bsp_udelay(1);
    }
    REG32(SUNIV_PIO_BASE + 0xA0UL) |= BIT(7);
    bsp_udelay(2);

    /* Send 0x73 (8-bit read cmd) + read 16-bit ID */
    REG32(SUNIV_PIO_BASE + 0xA0UL) &= ~BIT(7);
    bsp_udelay(2);
    for (int b = 7; b >= 0; b--) {
        REG32(SUNIV_PIO_BASE + 0xA0UL) &= ~BIT(9);
        if (0x73U & (1U << b)) REG32(SUNIV_PIO_BASE + 0xA0UL) |= BIT(8);
        else                   REG32(SUNIV_PIO_BASE + 0xA0UL) &= ~BIT(8);
        bsp_udelay(1);
        REG32(SUNIV_PIO_BASE + 0xA0UL) |= BIT(9);
        bsp_udelay(1);
    }
    uint16_t id = 0;
    for (int b = 0; b < 16; b++) {
        REG32(SUNIV_PIO_BASE + 0xA0UL) &= ~BIT(9);
        bsp_udelay(1);
        REG32(SUNIV_PIO_BASE + 0xA0UL) |= BIT(9);
        bsp_udelay(1);
        id = (uint16_t)((id << 1) | ((REG32(SUNIV_PIO_BASE + 0xA0UL) & BIT(10)) ? 1U : 0U));
    }
    REG32(SUNIV_PIO_BASE + 0xA0UL) |= BIT(7);

    if (id == 0x2828U) {
        return true;
    }
    REG32(SUNIV_PIO_BASE + 0x10UL) = save_pa_dat;
    REG32(SUNIV_PIO_BASE + 0x00UL) = save_pa_cfg;
    REG32(SUNIV_PIO_BASE + 0xA0UL) = save_pe_dat;
    REG32(SUNIV_PIO_BASE + 0x90UL) = save_pe_cfg0;
    REG32(SUNIV_PIO_BASE + 0x94UL) = save_pe_cfg1;
    return false;
}

static bool spl_bootloader_trigger_held(void)
{
    /* UART0 hotkey ('b' / 'B' / space) */
    while (REG32(UART0_LSR) & BIT(0)) {
        uint8_t c = (uint8_t)(REG32(UART0_RBR) & 0xFFU);
        if (c == 'b' || c == 'B' || c == ' ') {
            return true;
        }
    }
    /* ArkEPass B0.1 (SSD2828 10" price tag) has NO physical LRADC buttons;
     * floating LRADC0 sits mid-scale and would falsely trap boot in Bootloader. */
    if (spl_is_ssd2828_b01()) {
        spl_puts("[SPL] B0.1 (SSD2828 0x2828) detected -> skip LRADC hotkey\n");
        return false;
    }
    /* LRADC ch0: enable 250 Hz sampling, 25ms settle + 3 consecutive stable depressed reads */
    REG32(SPL_LRADC_INTC) = 0U;
    REG32(SPL_LRADC_INTS) = 0xFFFFFFFFUL;
    REG32(SPL_LRADC_CTRL) = (2UL << 24) | (1UL << 8) | BIT(6) | BIT(0);
    bsp_udelay(25000);
    uint32_t s1 = REG32(SPL_LRADC_DATA0) & 0x3FU;
    bsp_udelay(8000);
    uint32_t s2 = REG32(SPL_LRADC_DATA0) & 0x3FU;
    bsp_udelay(8000);
    uint32_t s3 = REG32(SPL_LRADC_DATA0) & 0x3FU;
    /* Idle pull-up is 62..63 (~2000 mV).
     * On ArkEPass v0.6, raw 0 (~0 mV) is KEY0 (the physical Power-On button!) and is also
     * the cold-reset LRADC_DATA0 value before VREF settles. Ignore raw 0..8 (< ~254 mV)
     * so normal power-on NEVER falsely enters Bootloader; require 3 stable reads of a
     * functional key (KEY1/KEY2/KEY3/KEY4 on v0.6, KEY1..KEY3 on v0.3/v0.5, KEY2..KEY6 on v0.2 -> raw 9..50). */
    uint32_t smin = s1, smax = s1;
    if (s2 < smin) smin = s2;
    if (s2 > smax) smax = s2;
    if (s3 < smin) smin = s3;
    if (s3 > smax) smax = s3;
    if (smin >= 9U && smax <= 50U && (smax - smin) <= 3U) {
        spl_puts("[SPL] Functional key held (lradc=");
        spl_putdec(s1);
        spl_putc('/');
        spl_putdec(s2);
        spl_putc('/');
        spl_putdec(s3);
        spl_puts(") -> Bootloader\n");
        return true;
    }
    return false;
}

/* ---------- SPI-NAND Region Loader (Bootloader / Slot A / Slot B) ---------- */
static bool load_spinand_region(const spinand_info_t *info, uint32_t start_blk, uint32_t num_blocks,
                                const char *name, uint32_t soc_id,
                                epass_fw_hdr_t *hdr_out, uint32_t *dt_ms_out)
{
    static uint8_t page_buf[2048];
    uint32_t end_blk = start_blk + num_blocks;
    uint32_t blk = start_blk;

    while (blk < end_blk && bsp_spinand_is_bad_block(blk)) {
        blk++;
    }
    if (blk >= end_blk) {
        spl_puts("[SPL] No good block in ");
        spl_puts(name);
        spl_puts("\n");
        return false;
    }

    if (bsp_spinand_read_page(blk * info->pages_per_block, 0U, page_buf, 2048U, NULL) != 0) {
        spl_puts("[SPL] Header read err in ");
        spl_puts(name);
        spl_puts("\n");
        return false;
    }

    epass_fw_hdr_t hdr;
    memcpy(&hdr, page_buf, sizeof(hdr));
    if (!epfw_header_is_valid(&hdr, soc_id)) {
        spl_puts("[SPL] Invalid EPFW in ");
        spl_puts(name);
        spl_puts(" (magic=");
        spl_puthex(hdr.magic);
        spl_puts(")\n");
        return false;
    }

    spl_puts("[SPL] ");
    spl_puts(name);
    spl_puts(" EPFW: ");
    spl_putdec(hdr.payload_len);
    spl_puts(" B (");
    spl_puts(hdr.build_tag);
    spl_puts(")\n");

    uint64_t t0 = bsp_timer_get_us64();
    uint8_t *dst = (uint8_t *)(uintptr_t)hdr.load_addr;
    uint32_t first_copy = 2048U - sizeof(hdr);
    if (first_copy > hdr.payload_len) {
        first_copy = hdr.payload_len;
    }
    memcpy(dst, page_buf + sizeof(hdr), first_copy);

    uint32_t copied = first_copy;
    uint32_t page_in_blk = 1U;

    while (copied < hdr.payload_len) {
        if (page_in_blk >= info->pages_per_block) {
            page_in_blk = 0U;
            blk++;
            while (blk < end_blk && bsp_spinand_is_bad_block(blk)) {
                blk++;
            }
            if (blk >= end_blk) {
                spl_puts("[SPL] NAND region truncated\n");
                return false;
            }
        }
        uint32_t rem = hdr.payload_len - copied;
        uint32_t phys_page = blk * info->pages_per_block + page_in_blk;
        if (rem >= 2048U) {
            if (bsp_spinand_read_page(phys_page, 0U, dst + copied, 2048U, NULL) != 0) {
                spl_puts("[SPL] NAND read err at page ");
                spl_putdec(phys_page);
                spl_puts("\n");
                return false;
            }
            copied += 2048U;
        } else {
            if (bsp_spinand_read_page(phys_page, 0U, page_buf, 2048U, NULL) != 0) {
                return false;
            }
            memcpy(dst + copied, page_buf, rem);
            copied += rem;
        }
        page_in_blk++;
    }

    uint32_t dt_ms = (uint32_t)((bsp_timer_get_us64() - t0) / 1000ULL);
    uint32_t got_crc = crc32_fast(dst, hdr.payload_len);
    if (got_crc != hdr.payload_crc) {
        spl_puts("[SPL] ");
        spl_puts(name);
        spl_puts(" CRC mismatch: got=");
        spl_puthex(got_crc);
        spl_puts(" exp=");
        spl_puthex(hdr.payload_crc);
        spl_puts("\n");
        return false;
    }

    *hdr_out = hdr;
    *dt_ms_out = dt_ms;
    return true;
}

static bool load_spinand_slot(const spinand_info_t *info, uint8_t slot,
                              uint32_t soc_id, epass_fw_hdr_t *hdr_out, uint32_t *dt_ms_out)
{
    uint32_t start_blk = (slot == 0U) ? EPASS_NAND_SLOT_A_START : EPASS_NAND_SLOT_B_START;
    return load_spinand_region(info, start_blk, EPASS_NAND_SLOT_NUM_BLOCKS,
                               slot == 0U ? "Slot A" : "Slot B", soc_id, hdr_out, dt_ms_out);
}

static bool try_boot_bootloader(const spinand_info_t *info, uint32_t dram_mib, uint32_t soc_id,
                                uint32_t bc_seq, uint32_t *entry_out)
{
    epass_fw_hdr_t hdr;
    uint32_t dt_ms = 0U;
    if (!load_spinand_region(info, EPASS_NAND_BL_START, EPASS_NAND_BL_NUM_BLOCKS,
                             "Bootloader", soc_id, &hdr, &dt_ms)) {
        return false;
    }
    spl_puts("[SPL] Bootloader loaded in ");
    spl_putdec(dt_ms);
    spl_puts(" ms -> jumping to ");
    spl_puthex(hdr.entry_addr);
    spl_puts("\n");
    write_boot_handoff(0U, EPASS_BOOT_SRC_UNKNOWN, false, false,
                       dram_mib, soc_id, dt_ms, bc_seq, hdr.build_tag);
    *entry_out = hdr.entry_addr;
    return true;
}

static bool try_boot_spinand_ab(uint32_t dram_mib, uint32_t soc_id, bool key_held, uint32_t *entry_out)
{
    if (bsp_spinand_init(true) != 0) {
        spl_puts("[SPL] SPI-NAND probe failed\n");
        return false;
    }
    const spinand_info_t *info = bsp_spinand_get_info();
    if (!info || info->page_size != 2048U) {
        return false;
    }

    epass_bootctrl_t bank_a, bank_b, bc;
    bool va = spl_read_bootctrl_bank(info, EPASS_NAND_BOOTCTRL_BLOCK_A, &bank_a);
    bool vb = spl_read_bootctrl_bank(info, EPASS_NAND_BOOTCTRL_BLOCK_B, &bank_b);
    int cur_bank = -1;
    (void)bootctrl_select(va ? &bank_a : NULL, vb ? &bank_b : NULL, &bc, &cur_bank);

    bool req_bl = bootctrl_consume_bootloader_request(&bc);
    if (req_bl) {
        spl_puts("[SPL] One-shot Bootloader request in bootctrl\n");
        (void)spl_write_bootctrl(info, &bc);
    }
    if (key_held || req_bl) {
        if (key_held) {
            spl_puts("[SPL] Bootloader key/UART trigger detected\n");
        }
        if (try_boot_bootloader(info, dram_mib, soc_id, bc.seq, entry_out)) {
            return true;
        }
        spl_puts("[SPL] Bootloader not installed, continuing normal boot...\n");
    }

    bool was_trial = (bc.trial_pending != 0U);
    uint8_t primary_slot = 0U;
    bool need_write = false;
    bool rolled_back = false;
    bootctrl_decide_boot(&bc, &primary_slot, &need_write, &rolled_back);

    if (rolled_back) {
        spl_puts("[SPL] Trial tries exhausted -> AUTO-ROLLBACK to Slot ");
        spl_putc(primary_slot == 0U ? 'A' : 'B');
        spl_puts("\n");
    } else if (was_trial) {
        spl_puts("[SPL] Trial boot Slot ");
        spl_putc(primary_slot == 0U ? 'A' : 'B');
        spl_puts(" (tries_left=");
        spl_putdec(bc.tries_left);
        spl_puts(")\n");
    }
    if (need_write) {
        (void)spl_write_bootctrl(info, &bc);
    }

    epass_fw_hdr_t hdr;
    uint32_t dt_ms = 0U;
    uint8_t chosen = primary_slot;
    bool ok = load_spinand_slot(info, primary_slot, soc_id, &hdr, &dt_ms);
    if (!ok) {
        uint8_t backup = primary_slot ^ 1U;
        spl_puts("[SPL] Primary Slot ");
        spl_putc(primary_slot == 0U ? 'A' : 'B');
        spl_puts(" failed -> falling back to Slot ");
        spl_putc(backup == 0U ? 'A' : 'B');
        spl_puts("\n");
        ok = load_spinand_slot(info, backup, soc_id, &hdr, &dt_ms);
        if (!ok) {
            spl_puts("[SPL] Both A/B slots failed -> launching Bootloader rescue!\n");
            return try_boot_bootloader(info, dram_mib, soc_id, bc.seq, entry_out);
        }
        chosen = backup;
        rolled_back = true;
        was_trial = false;
        bc.active_slot = backup;
        bc.trial_pending = 0U;
        bc.tries_left = 0U;
        bc.rollback_count++;
        (void)spl_write_bootctrl(info, &bc);
    }

    spl_puts("[SPL] Slot ");
    spl_putc(chosen == 0U ? 'A' : 'B');
    spl_puts(" loaded & CRC OK in ");
    spl_putdec(dt_ms);
    spl_puts(" ms -> jumping to ");
    spl_puthex(hdr.entry_addr);
    spl_puts("\n");

    write_boot_handoff(chosen,
                       chosen == 0U ? EPASS_BOOT_SRC_NAND_A : EPASS_BOOT_SRC_NAND_B,
                       was_trial && !rolled_back,
                       rolled_back,
                       dram_mib, soc_id, dt_ms, bc.seq, hdr.build_tag);
    *entry_out = hdr.entry_addr;
    return true;
}

void spl_main(void)
{
    bsp_ccu_init();
    bsp_timer_init_highres();
    spl_uart0_init();
    crc32_init_table();

    spl_puts("\n[SPL] ArkEPass suniv A/B eGON.BT0 (ArkEPass RTOS)\n");

    uint32_t dram_mb = spl_dram_init();
    if (dram_mb == 0U) {
        spl_puts("[SPL] FATAL: DRAM init failed!\n");
        for (;;) {}
    }
    bsp_dram_qos_init();
    uint32_t soc_id = (dram_mb >= 64U) ? EPASS_SOC_SUNIV_F1C200S : EPASS_SOC_SUNIV_F1C100S;

    spl_puts("[SPL] SoC: ");
    spl_puts(dram_mb >= 64U ? "F1C200s" : "F1C100s");
    spl_puts(" DRAM: ");
    spl_putdec(dram_mb);
    spl_puts(" MiB @ ");
    spl_putdec(spl_dram_get_clk_mhz());
    spl_puts(" MHz OK\n");

    bool key_held = spl_bootloader_trigger_held();
    bool want_bl = key_held;
    /* Check SPI-NAND bootctrl one-shot flags:
     *  - BOOT_MODE_SKIP_BL_KEY: post-FEL flash reboot -> ignore LRADC hotkey once so we boot straight to Slot A
     *  - BOOT_MODE_BOOTLOADER:  explicit 'reboot bootloader' -> enter Bootloader even with TF card inserted */
    if (bsp_spinand_init(true) == 0) {
        const spinand_info_t *ninfo = bsp_spinand_get_info();
        if (ninfo && ninfo->page_size == 2048U) {
            epass_bootctrl_t ba, bb, bc;
            bool va = spl_read_bootctrl_bank(ninfo, EPASS_NAND_BOOTCTRL_BLOCK_A, &ba);
            bool vb = spl_read_bootctrl_bank(ninfo, EPASS_NAND_BOOTCTRL_BLOCK_B, &bb);
            (void)bootctrl_select(va ? &ba : NULL, vb ? &bb : NULL, &bc, NULL);
            if (bootctrl_consume_skip_bl_key(&bc)) {
                spl_puts("[SPL] One-shot skip-BL-hotkey active (post-flash/OTA) -> direct normal boot\n");
                (void)spl_write_bootctrl(ninfo, &bc);
                want_bl = false;
            } else if (!want_bl && bootctrl_consume_bootloader_request(&bc)) {
                spl_puts("[SPL] One-shot Bootloader request in bootctrl\n");
                (void)spl_write_bootctrl(ninfo, &bc);
                want_bl = true;
            }
        }
    }

    uint32_t entry = 0U;
    if (want_bl) {
        if (try_boot_sd_bootloader(dram_mb, soc_id, &entry)) {
            spl_jump_to(entry);
        }
        if (try_boot_spinand_ab(dram_mb, soc_id, true, &entry)) {
            spl_jump_to(entry);
        }
    }
    if (try_boot_sd(dram_mb, soc_id, &entry) ||
        try_boot_spinand_ab(dram_mb, soc_id, false, &entry)) {
        spl_jump_to(entry);
    }

    spl_puts("[SPL] No valid EPFW image found on SD or SPI-NAND A/B. Halting.\n");
    for (;;) {
        if (REG32(UART0_LSR) & BIT(0)) {
            uint8_t c = (uint8_t)(REG32(UART0_RBR) & 0xFFU);
            if (c == 'r' || c == 'R') {
                bsp_wdt_reboot_now();
            }
        }
    }
}
