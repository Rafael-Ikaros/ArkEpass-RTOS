#include <stdbool.h>
#include <stdint.h>
#include "suniv_regs.h"

/* ARM926EJ-S (ARMv5TEJ) C11 <stdatomic.h> single-core helpers */

void __sync_synchronize(void)
{
    uint32_t zero = 0;
    __asm volatile ("mcr p15, 0, %0, c7, c10, 4" :: "r"(zero) : "memory");
}

unsigned int __atomic_exchange_4(volatile void *ptr, unsigned int val, int memorder)
{
    (void)memorder;
    uint32_t cpsr = suniv_irq_save();
    unsigned int old = *(volatile unsigned int *)ptr;
    *(volatile unsigned int *)ptr = val;
    suniv_irq_restore(cpsr);
    return old;
}

unsigned int __atomic_fetch_add_4(volatile void *ptr, unsigned int val, int memorder)
{
    (void)memorder;
    uint32_t cpsr = suniv_irq_save();
    unsigned int old = *(volatile unsigned int *)ptr;
    *(volatile unsigned int *)ptr = old + val;
    suniv_irq_restore(cpsr);
    return old;
}

unsigned int __atomic_fetch_sub_4(volatile void *ptr, unsigned int val, int memorder)
{
    (void)memorder;
    uint32_t cpsr = suniv_irq_save();
    unsigned int old = *(volatile unsigned int *)ptr;
    *(volatile unsigned int *)ptr = old - val;
    suniv_irq_restore(cpsr);
    return old;
}

bool __atomic_compare_exchange_4(volatile void *ptr, void *expected,
                                 unsigned int desired, bool weak,
                                 int success_memorder, int failure_memorder)
{
    (void)weak;
    (void)success_memorder;
    (void)failure_memorder;
    unsigned int exp = *(unsigned int *)expected;
    uint32_t cpsr = suniv_irq_save();
    unsigned int cur = *(volatile unsigned int *)ptr;
    bool ok = (cur == exp);
    if (ok) {
        *(volatile unsigned int *)ptr = desired;
    } else {
        *(unsigned int *)expected = cur;
    }
    suniv_irq_restore(cpsr);
    return ok;
}

unsigned char __atomic_exchange_1(volatile void *ptr, unsigned char val, int memorder)
{
    (void)memorder;
    uint32_t cpsr = suniv_irq_save();
    unsigned char old = *(volatile unsigned char *)ptr;
    *(volatile unsigned char *)ptr = val;
    suniv_irq_restore(cpsr);
    return old;
}

bool __atomic_compare_exchange_1(volatile void *ptr, void *expected,
                                 unsigned char desired, bool weak,
                                 int success_memorder, int failure_memorder)
{
    (void)weak;
    (void)success_memorder;
    (void)failure_memorder;
    unsigned char exp = *(unsigned char *)expected;
    uint32_t cpsr = suniv_irq_save();
    unsigned char cur = *(volatile unsigned char *)ptr;
    bool ok = (cur == exp);
    if (ok) {
        *(volatile unsigned char *)ptr = desired;
    } else {
        *(unsigned char *)expected = cur;
    }
    suniv_irq_restore(cpsr);
    return ok;
}
