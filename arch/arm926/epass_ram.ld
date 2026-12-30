ENTRY(_start)

MEMORY
{
    /* 36 MiB Cacheable main DDR1 (starting at 0x80008000 after vectors + MMU L1 table) */
    RAM (rwx) : ORIGIN = 0x80008000, LENGTH = 0x023F8000
    /* 28 MiB Non-Cacheable DMA / Display / Cedrus 1080p+SDROT pool */
    DMA (rw)  : ORIGIN = 0x82400000, LENGTH = 0x01C00000
}

/* Stack sizes for privileged modes (allocated at top of Cacheable RAM or dedicated BSS) */
__svc_stack_size = 0x4000;   /* 16 KiB */
__irq_stack_size = 0x4000;   /* 16 KiB */
__fiq_stack_size = 0x1000;   /*  4 KiB */
__abt_stack_size = 0x2000;   /*  8 KiB */
__und_stack_size = 0x2000;   /*  8 KiB */
__sys_stack_size = 0x4000;   /* 16 KiB initial C/main stack before scheduler */

SECTIONS
{
    .text : ALIGN(4)
    {
        KEEP(*(.text.boot))
        KEEP(*(.vectors))
        *(.text .text.* .gnu.linkonce.t.*)
        *(.glue_7t) *(.glue_7)
    } > RAM

    .rodata : ALIGN(8)
    {
        __rodata_start__ = .;
        *(.rodata .rodata.* .gnu.linkonce.r.*)
        __rodata_end__ = .;
    } > RAM

    .ARM.extab :
    {
        *(.ARM.extab* .gnu.linkonce.armextab.*)
    } > RAM

    .ARM.exidx :
    {
        __exidx_start = .;
        *(.ARM.exidx* .gnu.linkonce.armexidx.*)
        __exidx_end = .;
    } > RAM

    .preinit_array : ALIGN(4)
    {
        PROVIDE_HIDDEN(__preinit_array_start = .);
        KEEP(*(.preinit_array*))
        PROVIDE_HIDDEN(__preinit_array_end = .);
    } > RAM

    .init_array : ALIGN(4)
    {
        PROVIDE_HIDDEN(__init_array_start = .);
        KEEP(*(SORT(.init_array.*)))
        KEEP(*(.init_array*))
        PROVIDE_HIDDEN(__init_array_end = .);
    } > RAM

    .fini_array : ALIGN(4)
    {
        PROVIDE_HIDDEN(__fini_array_start = .);
        KEEP(*(SORT(.fini_array.*)))
        KEEP(*(.fini_array*))
        PROVIDE_HIDDEN(__fini_array_end = .);
    } > RAM

    .data : ALIGN(8)
    {
        *(.data .data.* .gnu.linkonce.d.*)
    } > RAM

    .bss (NOLOAD) : ALIGN(8)
    {
        __bss_start__ = .;
        *(.bss .bss.* .gnu.linkonce.b.*)
        *(COMMON)
        . = ALIGN(8);
        __bss_end__ = .;
    } > RAM

    .stacks (NOLOAD) : ALIGN(8)
    {
        __stacks_start__ = .;
        . += __und_stack_size;
        __und_stack_top__ = .;
        . += __abt_stack_size;
        __abt_stack_top__ = .;
        . += __fiq_stack_size;
        __fiq_stack_top__ = .;
        . += __irq_stack_size;
        __irq_stack_top__ = .;
        . += __svc_stack_size;
        __svc_stack_top__ = .;
        . += __sys_stack_size;
        __sys_stack_top__ = .;
    } > RAM

    . = ALIGN(4096);
    __heap_start__ = .;
    __heap_end__   = ORIGIN(RAM) + LENGTH(RAM);

    __dma_pool_start__ = ORIGIN(DMA);
    __dma_pool_end__   = ORIGIN(DMA) + LENGTH(DMA);
    __mmu_table_addr__ = 0x80004000;
}
