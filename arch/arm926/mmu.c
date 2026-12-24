#include <stdint.h>
#include "arm926_mem.h"
#include "epass_fw_header.h"

extern uint32_t __mmu_table_addr__[];
extern uint8_t  __heap_end__[];
extern uint8_t  __dma_pool_start__[];
extern uint8_t  __dma_pool_end__[];

/* Populated by arm926_mmu_init() (runs AFTER .bss clear in start.S) */
uint32_t  g_arm926_dram_mib  = 0U;
uintptr_t g_arm926_heap_end  = 0U;
uintptr_t g_arm926_dma_start = 0U;
uintptr_t g_arm926_dma_end   = 0U;

/*
 * ARMv5TEJ L1 Section Descriptor (1 MiB per entry, 4096 entries = 16 KiB):
 *   [31:20] Section base address
 *   [11:10] AP = 0b11 (Full R/W in privileged & user modes)
 *   [8:5]   Domain = 0
 *   [4]     1 (Required SBO on ARM926EJ-S)
 *   [3]     C (Cacheable)
 *   [2]     B (Bufferable)
 *   [1:0]   0b10 (Section)
 */
#define MMU_SECT_DEVICE_NC      0x00000C12UL  /* C=0, B=0: Strongly-ordered / Non-Cacheable */
#define MMU_SECT_NORMAL_WB      0x00000C1EUL  /* C=1, B=1: Cacheable, Write-Back */

/* Non-destructive DRAM size detection before MMU/cache enable:
 *   1. Prefer SPL boot handoff struct at 0x80003F00 if magic/version look valid.
 *   2. Fallback (e.g. direct xfel RAM boot): probe +32 MiB alias at 0x80003E00 vs 0x82003E00. */
static uint32_t detect_dram_mib_early(void)
{
    const volatile epass_boot_handoff_t *bh =
        (const volatile epass_boot_handoff_t *)(uintptr_t)EPASS_BOOT_HANDOFF_ADDR;
    if (bh->magic == EPASS_BOOT_HANDOFF_MAGIC && bh->version == 1U &&
        (bh->dram_mib == 32U || bh->dram_mib == 64U)) {
        return bh->dram_mib;
    }

    volatile uint32_t *p0 = (volatile uint32_t *)0x80003E00UL;
    volatile uint32_t *p1 = (volatile uint32_t *)0x82003E00UL;
    uint32_t saved0 = *p0;
    uint32_t saved1 = *p1;

    *p0 = 0x55AA1234UL;
    *p1 = 0xAA559876UL;
    uint32_t check0 = *p0;

    *p1 = saved1;
    *p0 = saved0;

    return (check0 == 0xAA559876UL) ? 32U : 64U;
}

void arm926_mmu_init(void)
{
    volatile uint32_t *ttb = (volatile uint32_t *)__mmu_table_addr__;
    uint32_t dram_mib = detect_dram_mib_early();
    uint32_t wb_end_mb;
    uint32_t mb;

    g_arm926_dram_mib = dram_mib;

#ifdef EPASS_BOOTLOADER_BUILD
    /* Bootloader (32 MiB & 64 MiB safe):
     * 0x80000000 .. 0x81DFFFFF (30 MiB): Cacheable WB (RTOS load + BL + RAM MSC)
     * 0x81E00000 .. 0x81FFFFFF ( 2 MiB): Non-Cacheable DMA / Display framebuffer */
    g_arm926_heap_end  = (uintptr_t)__heap_end__;
    g_arm926_dma_start = (uintptr_t)__dma_pool_start__;
    g_arm926_dma_end   = (uintptr_t)__dma_pool_end__;
    wb_end_mb          = 0x81EU;
#else
    if (dram_mib <= 32U) {
        /* Allwinner F1C100s (32 MiB DDR1: 0x80000000 .. 0x81FFFFFF):
         * 0x80000000 .. 0x811FFFFF (18 MiB): Cacheable WB (static ~5.5 MiB + ~12.5 MiB Heap)
         * 0x81200000 .. 0x81FFFFFF (14 MiB): Non-Cacheable DMA / Display / Cedrus 720p pool */
        g_arm926_heap_end  = 0x81200000UL;
        g_arm926_dma_start = 0x81200000UL;
        g_arm926_dma_end   = 0x82000000UL;
        wb_end_mb          = 0x812U;
    } else {
        /* Allwinner F1C200s (64 MiB DDR1: 0x80000000 .. 0x83FFFFFF):
         * 0x80000000 .. 0x823FFFFF (36 MiB): Cacheable WB
         * 0x82400000 .. 0x83FFFFFF (28 MiB): Non-Cacheable DMA / Display / Cedrus 1080p+SDROT pool */
        g_arm926_heap_end  = 0x82400000UL;
        g_arm926_dma_start = 0x82400000UL;
        g_arm926_dma_end   = 0x84000000UL;
        wb_end_mb          = 0x824U;
    }
#endif

    for (mb = 0; mb < 4096; mb++) {
        uint32_t addr = mb << 20;
        uint32_t attr = MMU_SECT_DEVICE_NC;

        if (mb >= 0x800U && mb < wb_end_mb) {
            attr = MMU_SECT_NORMAL_WB;
        }
        ttb[mb] = addr | attr;
    }

    /* Domain 0 = Client (0b01) */
    __asm volatile (
        "mov r0, #0                     \n\t"
        "mcr p15, 0, r0, c7, c7, 0      \n\t" /* Invalidate I+D caches */
        "mcr p15, 0, r0, c7, c10, 4     \n\t" /* Drain write buffer */
        "mcr p15, 0, r0, c8, c7, 0      \n\t" /* Invalidate unified TLB */
        "mcr p15, 0, %0, c2, c0, 0      \n\t" /* Set TTBR0 */
        "mov r0, #1                     \n\t"
        "mcr p15, 0, r0, c3, c0, 0      \n\t" /* DACR: Domain 0 Client */
        "mrc p15, 0, r0, c1, c0, 0      \n\t" /* Read SCTLR */
        "bic r0, r0, #(1 << 13)         \n\t" /* V=0: vectors at 0x00000000 */
        "bic r0, r0, #(1 << 1)          \n\t" /* A=0 */
        "orr r0, r0, #(1 << 0)          \n\t" /* M=1: enable MMU */
        "orr r0, r0, #(1 << 2)          \n\t" /* C=1: enable D-cache */
        "orr r0, r0, #(1 << 12)         \n\t" /* I=1: enable I-cache */
        "mcr p15, 0, r0, c1, c0, 0      \n\t" /* Write SCTLR */
        "nop                            \n\t"
        "nop                            \n\t"
        "nop                            \n\t"
        :
        : "r"(ttb)
        : "r0", "memory"
    );
}

void arm926_dcache_clean_all(void)
{
    /* ARM926EJ-S test-and-clean D-cache loop (single instruction!) */
    __asm volatile (
        "1: mrc p15, 0, r15, c7, c10, 3 \n\t"
        "   bne 1b                      \n\t"
        "   mov r0, #0                  \n\t"
        "   mcr p15, 0, r0, c7, c10, 4  \n\t" /* Drain write buffer */
        :
        :
        : "r0", "cc", "memory"
    );
}

void arm926_dcache_clean_invalidate_all(void)
{
    __asm volatile (
        "1: mrc p15, 0, r15, c7, c14, 3 \n\t"
        "   bne 1b                      \n\t"
        "   mov r0, #0                  \n\t"
        "   mcr p15, 0, r0, c7, c10, 4  \n\t"
        :
        :
        : "r0", "cc", "memory"
    );
}

void arm926_icache_invalidate_all(void)
{
    __asm volatile (
        "mov r0, #0                     \n\t"
        "mcr p15, 0, r0, c7, c5, 0      \n\t" /* Invalidate entire I-cache */
        "mcr p15, 0, r0, c7, c10, 4     \n\t" /* Drain write buffer */
        :
        :
        : "r0", "memory"
    );
}
