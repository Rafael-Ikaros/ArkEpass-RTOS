    .syntax unified
    .arm
    .section .text.boot, "ax"
    .global _start
    .global _vectors
    .global bsp_fault_dump_c

_start:
    b       reset_handler

    /* 64-byte exception vector table copied to SRAM A (0x00000000) */
    .align 5
_vectors:
    ldr     pc, [pc, #24]       /* 0x00: Reset */
    ldr     pc, [pc, #24]       /* 0x04: Undefined instruction */
    ldr     pc, [pc, #24]       /* 0x08: SWI (FreeRTOS portYIELD) */
    ldr     pc, [pc, #24]       /* 0x0C: Prefetch abort */
    ldr     pc, [pc, #24]       /* 0x10: Data abort */
    ldr     pc, [pc, #24]       /* 0x14: Reserved */
    ldr     pc, [pc, #24]       /* 0x18: IRQ */
    ldr     pc, [pc, #24]       /* 0x1C: FIQ */

    .word   reset_handler
    .word   und_handler
    .word   vPortYieldProcessor
    .word   pabt_handler
    .word   dabt_handler
    .word   reserved_handler
    .word   vPortIRQHandler
    .word   fiq_handler

reset_handler:
    /* Force SVC mode, disable IRQ and FIQ */
    msr     cpsr_c, #0xD3

    /* Clean & invalidate D-cache before disabling (safe if U-Boot/SPL left it on) */
0:
    mrc     p15, 0, r15, c7, c14, 3
    bne     0b
    mov     r0, #0
    mcr     p15, 0, r0, c7, c10, 4  /* Drain write buffer */

    /* Disable MMU, caches, alignment fault, high vectors (V=0) */
    mrc     p15, 0, r0, c1, c0, 0
    bic     r0, r0, #(1 << 0)     /* M: MMU off */
    bic     r0, r0, #(1 << 1)     /* A: alignment check off */
    bic     r0, r0, #(1 << 2)     /* C: D-cache off */
    bic     r0, r0, #(1 << 12)    /* I: I-cache off */
    bic     r0, r0, #(1 << 13)    /* V: low vectors at 0x00000000 */
    mcr     p15, 0, r0, c1, c0, 0

    /* Invalidate I-cache, D-cache, drain write buffer, invalidate TLBs */
    mov     r0, #0
    mcr     p15, 0, r0, c7, c7, 0
    mcr     p15, 0, r0, c7, c10, 4
    mcr     p15, 0, r0, c8, c7, 0

    /* Copy 64-byte vector table into SRAM A (0x00000000) */
    ldr     r0, =_vectors
    mov     r1, #0x00000000
    mov     r2, #16
1:
    ldr     r3, [r0], #4
    str     r3, [r1], #4
    subs    r2, r2, #1
    bne     1b

    /* Setup per-mode stacks (all 8-byte aligned) */
    msr     cpsr_c, #0xDB       /* UND */
    ldr     sp, =__und_stack_top__

    msr     cpsr_c, #0xD7       /* ABT */
    ldr     sp, =__abt_stack_top__

    msr     cpsr_c, #0xD1       /* FIQ */
    ldr     sp, =__fiq_stack_top__

    msr     cpsr_c, #0xD2       /* IRQ */
    ldr     sp, =__irq_stack_top__

    msr     cpsr_c, #0xDF       /* SYS (stack initialized; tasks start here) */
    ldr     sp, =__sys_stack_top__

    msr     cpsr_c, #0xD3       /* SVC (main + vPortISRStartFirstTask must run in SVC) */
    ldr     sp, =__svc_stack_top__

    /* Clear .bss */
    ldr     r0, =__bss_start__
    ldr     r1, =__bss_end__
    mov     r2, #0
2:
    cmp     r0, r1
    strlo   r2, [r0], #4
    blo     2b

    /* Initialize 1:1 MMU table & enable I-Cache / D-Cache */
    bl      arm926_mmu_init

    /* Run C++ / constructor init arrays if any, then main */
    bl      __libc_init_array
    bl      main

halt_loop:
    mov     r0, #0
    mcr     p15, 0, r0, c7, c0, 4   /* ARM926EJ-S Wait For Interrupt */
    b       halt_loop

/* Exception fault stubs: preserve r0-r12, task SP/LR, exc LR/SPSR/DFSR/FAR and dump over UART0 */
und_handler:
    stmfd   sp!, {r0-r12}
    mov     r0, #1
    b       fault_common
pabt_handler:
    stmfd   sp!, {r0-r12}
    mov     r0, #2
    b       fault_common
dabt_handler:
    stmfd   sp!, {r0-r12}
    mov     r0, #3
    b       fault_common
reserved_handler:
    stmfd   sp!, {r0-r12}
    mov     r0, #4
    b       fault_common
fiq_handler:
    stmfd   sp!, {r0-r12}
    mov     r0, #5
fault_common:
    /* Capture interrupted USR/SYS task SP & LR without switching processor mode */
    stmfd   sp, {sp, lr}^
    nop
    sub     sp, sp, #8
    mov     r1, lr
    mrs     r2, spsr
    mrc     p15, 0, r3, c5, c0, 0   /* DFSR */
    mrc     p15, 0, r4, c6, c0, 0   /* FAR */
    stmfd   sp!, {r1-r4}
    mov     r1, sp                  /* r1 = const uint32_t regs[19] */
    bic     sp, sp, #7              /* Guarantee 8-byte ARM EABI stack alignment */
    bl      bsp_fault_dump_c
    b       halt_loop
