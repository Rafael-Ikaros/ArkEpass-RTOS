    .section .egon_header, "ax", %progbits
    .arm
    .global _spl_egon_head
_spl_egon_head:
    /* +0x00: ARM branch over 96-byte Allwinner eGON.BT0 header */
    b       spl_reset
    /* +0x04: Allwinner BROM magic "eGON.BT0" */
    .ascii  "eGON.BT0"
    /* +0x0C: Checksum (seed 0x5F0A6C39, patched by pack_images.py) */
    .word   0x5F0A6C39
    /* +0x10: SPL length in bytes (patched by pack_images.py, multiple of 4 KiB) */
    .word   0x00004000
    /* +0x14: pub_head_size */
    .word   0x00000030
    /* +0x18: spl_signature */
    .byte   'S', 'P', 'L', 0x02
    /* +0x1C..0x5F: reserved fields (0x28 = boot_media written by BROM) */
    .space  (0x60 - 0x1C), 0

    .section .text.spl_reset, "ax", %progbits
    .arm
    .global spl_reset
spl_reset:
    /* Save BROM FEL state if needed, switch to SVC with IRQ/FIQ disabled */
    mrs     r0, cpsr
    bic     r0, r0, #0x1F
    orr     r0, r0, #0xD3
    msr     cpsr_c, r0

    /* Disable MMU, D-cache; invalidate I/D caches; enable I-cache for fast SPI/CRC */
    mrc     p15, 0, r0, c1, c0, 0
    bic     r0, r0, #(1 << 0)     /* MMU off */
    bic     r0, r0, #(1 << 2)     /* D-cache off */
    bic     r0, r0, #(1 << 13)    /* Low vectors 0x00000000 */
    orr     r0, r0, #(1 << 12)    /* I-cache on */
    mcr     p15, 0, r0, c1, c0, 0
    mov     r0, #0
    mcr     p15, 0, r0, c7, c7, 0 /* Invalidate I+D caches */
    mcr     p15, 0, r0, c7, c10, 4 /* Drain write buffer */

    /* Clear .bss */
    ldr     r0, =__spl_bss_start__
    ldr     r1, =__spl_bss_end__
    mov     r2, #0
1:
    cmp     r0, r1
    strlo   r2, [r0], #4
    blo     1b

    /* Set SRAM stack and jump to C */
    ldr     sp, =__spl_stack_top__
    bl      spl_main

2:
    b       2b

    .global spl_jump_to
    .type spl_jump_to, %function
spl_jump_to:
    /* r0 = entry address (0x80008000) */
    mov     r4, r0
    mrc     p15, 0, r1, c1, c0, 0
    bic     r1, r1, #(1 << 12)    /* Disable I-cache before handoff */
    mcr     p15, 0, r1, c1, c0, 0
    mov     r1, #0
    mcr     p15, 0, r1, c7, c7, 0 /* Invalidate I+D caches */
    mcr     p15, 0, r1, c7, c10, 4
    bx      r4
