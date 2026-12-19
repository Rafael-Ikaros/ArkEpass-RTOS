#include <stdint.h>

extern uint32_t __mmu_table_addr__[];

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

void arm926_mmu_init(void)
{
    volatile uint32_t *ttb = (volatile uint32_t *)__mmu_table_addr__;
    uint32_t mb;

    for (mb = 0; mb < 4096; mb++) {
        uint32_t addr = mb << 20;
        uint32_t attr = MMU_SECT_DEVICE_NC;

#ifdef EPASS_BOOTLOADER_BUILD
        /* Bootloader (32 MiB & 64 MiB safe):
         * 0x80000000 .. 0x81DFFFFF (30 MiB): Cacheable WB (RTOS load + BL + RAM MSC)
         * 0x81E00000 .. 0x81FFFFFF ( 2 MiB): Non-Cacheable DMA / Display framebuffer */
        if (mb >= 0x800 && mb < 0x81E) {
            attr = MMU_SECT_NORMAL_WB;
        }
#else
        /* 0x80000000 .. 0x82FFFFFF (48 MiB): Main DDR1 Cacheable Write-Back */
        /* 0x83000000 .. 0x83FFFFFF (16 MiB): DMA / Display / Cedrus Non-Cacheable */
        if (mb >= 0x800 && mb < 0x830) {
            attr = MMU_SECT_NORMAL_WB;
        }
#endif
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
