    .section .text.bl_jump, "ax", %progbits
    .arm

    /* void bl_chainload(uint32_t entry_addr)
     * Cleanly shuts down IRQs, cleans & disables ARM926 caches/MMU,
     * and branches to the loaded RTOS entry point (e.g. 0x80008000). */
    .global bl_chainload
    .type bl_chainload, %function
bl_chainload:
    mov     r4, r0

    /* Disable IRQ & FIQ in SVC mode */
    mrs     r0, cpsr
    bic     r0, r0, #0x1F
    orr     r0, r0, #0xD3
    msr     cpsr_c, r0

    /* Disable all INTC interrupts (SUNIV_INTC_BASE = 0x01C20400, EN0=+0x20, EN1=+0x24) */
    ldr     r1, =0x01C20420
    mov     r0, #0
    str     r0, [r1]
    str     r0, [r1, #4]

    /* Clean & invalidate entire ARM926 D-cache (single-instruction test/clean/inv loop) */
1:  mrc     p15, 0, r15, c7, c14, 3
    bne     1b
    mov     r0, #0
    mcr     p15, 0, r0, c7, c10, 4      /* Drain write buffer */

    /* Disable MMU, D-cache, I-cache; low vectors (V=0) */
    mrc     p15, 0, r0, c1, c0, 0
    bic     r0, r0, #(1 << 0)           /* MMU off */
    bic     r0, r0, #(1 << 2)           /* D-cache off */
    bic     r0, r0, #(1 << 12)          /* I-cache off */
    bic     r0, r0, #(1 << 13)          /* V=0 */
    mcr     p15, 0, r0, c1, c0, 0

    /* Invalidate I+D caches and unified TLB */
    mov     r0, #0
    mcr     p15, 0, r0, c7, c7, 0
    mcr     p15, 0, r0, c8, c7, 0
    mcr     p15, 0, r0, c7, c10, 4

    bx      r4

    /* void bl_jump_to_fel(void)
     * Software entry into Allwinner suniv BROM FEL (0xFFFF0020) without physical FEL button! */
    .global bl_jump_to_fel
    .type bl_jump_to_fel, %function
bl_jump_to_fel:
    /* Disable IRQ & FIQ in SVC mode */
    mrs     r0, cpsr
    bic     r0, r0, #0x1F
    orr     r0, r0, #0xD3
    msr     cpsr_c, r0

    /* Mask all INTC interrupts */
    ldr     r1, =0x01C20420
    mov     r0, #0
    str     r0, [r1]
    str     r0, [r1, #4]

    /* Stop WDT (0x01C20CB8 = 0) and Timer0 (0x01C20C10 = 0) */
    ldr     r1, =0x01C20CB8
    str     r0, [r1]
    ldr     r1, =0x01C20C10
    str     r0, [r1]

    /* Disable DEBE (0x01E60800) & TCON0 (0x01C0C000) so no DMA runs during BROM FEL */
    ldr     r1, =0x01E60800
    str     r0, [r1]
    ldr     r1, =0x01C0C000
    str     r0, [r1]

    /* Restore CPU_CLK_SRC to OSC24M (0x01C20050 = 0x10000) & AHB/APB to reset defaults */
    ldr     r1, =0x01C20050
    ldr     r2, =0x00010000
    str     r2, [r1]
    ldr     r1, =0x01C20054
    ldr     r2, =0x00001010
    str     r2, [r1]

    /* Reset SPI0 (bit 20) and USB OTG (bit 24) + PHY so BROM & xfel start from clean reset state */
    ldr     r1, =0x01C200CC             /* CCU_USBPHY_CFG */
    str     r0, [r1]
    ldr     r1, =0x01C202C0             /* CCU_BUS_SOFT_RST0 */
    ldr     r2, [r1]
    bic     r2, r2, #(1 << 24)
    bic     r2, r2, #(1 << 20)
    str     r2, [r1]
    ldr     r1, =0x01C20060             /* CCU_BUS_CLK_GATING0 */
    ldr     r2, [r1]
    bic     r2, r2, #(1 << 24)
    bic     r2, r2, #(1 << 20)
    str     r2, [r1]

    /* Clean & invalidate D-cache, drain write buffer */
2:  mrc     p15, 0, r15, c7, c14, 3
    bne     2b
    mov     r0, #0
    mcr     p15, 0, r0, c7, c10, 4

    /* Disable MMU, D-cache, I-cache; restore High Vectors (V=1 -> BROM @ 0xFFFF0000) */
    mrc     p15, 0, r0, c1, c0, 0
    bic     r0, r0, #(1 << 0)
    bic     r0, r0, #(1 << 2)
    bic     r0, r0, #(1 << 12)
    orr     r0, r0, #(1 << 13)          /* V=1 high vectors for BROM */
    mcr     p15, 0, r0, c1, c0, 0

    mov     r0, #0
    mcr     p15, 0, r0, c7, c7, 0
    mcr     p15, 0, r0, c8, c7, 0
    mcr     p15, 0, r0, c7, c10, 4

    /* Place stack in SRAM A1 and jump directly into suniv BROM FEL entry */
    ldr     sp, =0x00007C00
    ldr     r4, =0xFFFF0020
    bx      r4
