OUTPUT_FORMAT("elf32-littlearm", "elf32-littlearm", "elf32-littlearm")
OUTPUT_ARCH(arm)
ENTRY(_spl_egon_head)

MEMORY
{
    SRAM (rwx) : ORIGIN = 0x00000000, LENGTH = 32K
}

SECTIONS
{
    . = 0x00000000;

    .egon_header : {
        KEEP(*(.egon_header))
    } > SRAM

    .text : {
        *(.text.spl_reset)
        *(.text .text.*)
    } > SRAM

    .rodata : ALIGN(4) {
        *(.rodata .rodata.*)
    } > SRAM

    .data : ALIGN(4) {
        *(.data .data.*)
    } > SRAM

    . = ALIGN(4);
    __spl_bss_start__ = .;
    .bss (NOLOAD) : {
        *(.bss .bss.*)
        *(COMMON)
    } > SRAM
    . = ALIGN(4);
    __spl_bss_end__ = .;

    __spl_stack_top__ = ORIGIN(SRAM) + LENGTH(SRAM) - 64;

    /DISCARD/ : {
        *(.ARM.exidx* .ARM.extab* .comment .note*)
    }
}
