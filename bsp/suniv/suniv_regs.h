#pragma once

#include <stdint.h>

#define REG32(addr) (*(volatile uint32_t *)(uintptr_t)(addr))
#define BIT(n)      (1UL << (n))

/* Allwinner F1C100s / F1C200s (suniv) Peripheral Physical Base Addresses */
#define SUNIV_SRAM_A_BASE       0x00000000UL
#define SUNIV_SRAM_CTL_BASE     0x01C00000UL
#define SUNIV_DRAMC_BASE        0x01C01000UL
#define SUNIV_DMA_BASE          0x01C02000UL
#define SUNIV_SPI0_BASE         0x01C05000UL
#define SUNIV_SPI1_BASE         0x01C06000UL
#define SUNIV_TCON_BASE         0x01C0C000UL
#define SUNIV_VE_BASE           0x01C0E000UL
#define SUNIV_MMC0_BASE         0x01C0F000UL
#define SUNIV_MMC1_BASE         0x01C10000UL
#define SUNIV_MUSB_BASE         0x01C13000UL
#define SUNIV_USBPHY_BASE       0x01C13400UL
#define SUNIV_CCU_BASE          0x01C20000UL
#define SUNIV_INTC_BASE         0x01C20400UL
#define SUNIV_PIO_BASE          0x01C20800UL
#define SUNIV_TIMER_BASE        0x01C20C00UL
#define SUNIV_WDT_BASE          0x01C20CA0UL
#define SUNIV_PWM_BASE          0x01C21000UL
#define SUNIV_LRADC_BASE        0x01C23400UL
#define SUNIV_GPADC_BASE        0x01C24800UL
#define SUNIV_UART0_BASE        0x01C25000UL
#define SUNIV_UART1_BASE        0x01C25400UL
#define SUNIV_UART2_BASE        0x01C25800UL
#define SUNIV_I2C0_BASE         0x01C27000UL
#define SUNIV_I2C1_BASE         0x01C27400UL
#define SUNIV_I2C2_BASE         0x01C27800UL
#define SUNIV_DEFE_BASE         0x01E00000UL
#define SUNIV_DEBE_BASE         0x01E60000UL

/* Suniv INTC IRQ numbers (from suniv-f1c100s.dtsi) */
#define SUNIV_IRQ_NMI           0
#define SUNIV_IRQ_UART0         1
#define SUNIV_IRQ_UART1         2
#define SUNIV_IRQ_UART2         3
#define SUNIV_IRQ_I2C0          7
#define SUNIV_IRQ_SPI0          10
#define SUNIV_IRQ_SPI1          11
#define SUNIV_IRQ_TIMER0        13
#define SUNIV_IRQ_TIMER1        14
#define SUNIV_IRQ_TIMER2        15
#define SUNIV_IRQ_DMA           18
#define SUNIV_IRQ_LRADC         22
#define SUNIV_IRQ_MMC0          23
#define SUNIV_IRQ_USBOTG        26
#define SUNIV_IRQ_TCON0         29
#define SUNIV_IRQ_DEFE          30
#define SUNIV_IRQ_DEBE          31
#define SUNIV_IRQ_VE            34
#define SUNIV_IRQ_PIOD          38
#define SUNIV_IRQ_PIOE          39
#define SUNIV_IRQ_PIOF          40
#define SUNIV_IRQ_MAX           64

/* OSC frequencies */
#define SUNIV_OSC24M_HZ         24000000UL
#define SUNIV_OSC32K_HZ         32768UL

/* ARM926EJ-S (ARMv5TEJ) lacks ARMv6+ `wfi` and `cpsid` instructions */
static inline void suniv_wfi(void)
{
    uint32_t zero = 0;
    __asm volatile ("mcr p15, 0, %0, c7, c0, 4" :: "r"(zero) : "memory");
}

static inline uint32_t suniv_irq_save(void)
{
    uint32_t cpsr;
    uint32_t masked;
    __asm volatile (
        "mrs %0, cpsr\n"
        "orr %1, %0, #0x80\n"
        "msr cpsr_c, %1\n"
        : "=&r"(cpsr), "=&r"(masked)
        :
        : "memory");
    return cpsr;
}

static inline void suniv_irq_restore(uint32_t cpsr)
{
    __asm volatile ("msr cpsr_c, %0" :: "r"(cpsr) : "memory");
}
