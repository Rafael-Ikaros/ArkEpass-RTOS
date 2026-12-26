/*
 * Standalone Allwinner F1C100s / F1C200s (suniv) FEL DDR1 Init Stub
 *
 * Compiled directly from this repository's verified `spl/spl_dram.c` (derived
 * from U-Boot arch/arm/mach-sunxi/dram_suniv.c, 204 MHz with 156 MHz fallback)
 * for execution via Allwinner BROM FEL_RUN at SRAM 0x00002000.
 *
 * BROM invokes FEL_RUN targets via standard ARM EABI call and resumes the USB
 * FEL command loop when the function returns. On return, DRAM is active at
 * 0x80000000 and the detected size in MiB (32 or 64) is stored at 0x00002F00:
 *   0x00002F00: 0x31524444 ("DDR1" LE)
 *   0x00002F04: detected DRAM size in MiB (0 on failure)
 *
 * Reproducible build command (WSL / arm-none-eabi-gcc):
 *   arm-none-eabi-gcc -mcpu=arm926ej-s -marm -Os -ffreestanding -nostdlib \
 *     -fno-builtin -fno-stack-protector -Iinclude -Ibsp/suniv \
 *     -Wl,-Ttext=0x00002000 -Wl,-e,fel_ddr_entry -Wl,--gc-sections \
 *     spl/fel_ddr_stub.c -o /tmp/fel_ddr_stub.elf
 *   arm-none-eabi-objcopy -O binary /tmp/fel_ddr_stub.elf /tmp/fel_ddr_stub.bin
 */

#include <stdint.h>
#include "suniv_regs.h"

#define FEL_DDR_RESULT_ADDR  0x00002F00UL
#define FEL_DDR_RESULT_MAGIC 0x31524444UL /* "DDR1" LE */

#define TMR_IRQ_EN_REG       (SUNIV_TIMER_BASE + 0x00UL)
#define TMR_CTL_REG(n)       (SUNIV_TIMER_BASE + 0x10UL + 0x10UL * (n))
#define TMR_INTVAL_REG(n)    (SUNIV_TIMER_BASE + 0x14UL + 0x10UL * (n))
#define TMR_CNTVAL_REG(n)    (SUNIV_TIMER_BASE + 0x18UL + 0x10UL * (n))

#define TMR_CTL_ENABLE       BIT(0)
#define TMR_CTL_RELOAD       BIT(1)
#define TMR_CTL_SRC_OSC24M   (1UL << 2)

static void fel_timer1_init(void)
{
    REG32(TMR_IRQ_EN_REG) &= ~BIT(1);
    REG32(TMR_CTL_REG(1)) = 0UL;
    REG32(TMR_INTVAL_REG(1)) = 0xFFFFFFFFUL;
    REG32(TMR_CTL_REG(1)) = TMR_CTL_ENABLE | TMR_CTL_RELOAD | TMR_CTL_SRC_OSC24M;
}

void bsp_udelay(uint32_t us)
{
    uint32_t target = us * 24U;
    uint32_t prev = REG32(TMR_CNTVAL_REG(1));
    uint32_t elapsed = 0U;

    while (elapsed < target) {
        uint32_t cur = REG32(TMR_CNTVAL_REG(1));
        elapsed += (prev - cur);
        prev = cur;
    }
}

/* Pull in the exact verified DRAM init implementation from spl/spl_dram.c */
#include "spl_dram.c"

__attribute__((section(".text.entry"), used))
uint32_t fel_ddr_entry(void)
{
    fel_timer1_init();
    uint32_t mib = spl_dram_init();
    volatile uint32_t *res = (volatile uint32_t *)(uintptr_t)FEL_DDR_RESULT_ADDR;
    res[0] = FEL_DDR_RESULT_MAGIC;
    res[1] = mib;
    return mib;
}
