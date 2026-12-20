#pragma once

#include <stdint.h>

/* Runtime-detected suniv DDR1 memory layout populated by arm926_mmu_init()
 * before MMU/cache enable:
 *   - F1C200s (64 MiB): RAM 0x80008000..0x82FFFFFF (48 MiB), DMA 0x83000000..0x83FFFFFF (16 MiB)
 *   - F1C100s (32 MiB): RAM 0x80008000..0x811FFFFF (18 MiB), DMA 0x81200000..0x81FFFFFF (14 MiB)
 *   - Bootloader build: RAM ..0x81DFFFFF (30 MiB), DMA 0x81E00000..0x81FFFFFF (2 MiB)
 */
extern uint32_t  g_arm926_dram_mib;
extern uintptr_t g_arm926_heap_end;
extern uintptr_t g_arm926_dma_start;
extern uintptr_t g_arm926_dma_end;

void arm926_dcache_clean_all(void);
void arm926_dcache_clean_invalidate_all(void);
void arm926_icache_invalidate_all(void);
