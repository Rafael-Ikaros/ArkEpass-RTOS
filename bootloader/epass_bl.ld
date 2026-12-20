ENTRY(_start)

MEMORY
{
    /* 3 MiB Cacheable Bootloader RAM @ 0x81008000 (safely above 0x80008000 RTOS load zone,
     * and safely below 0x81300000 10 MiB Virtual USB Rescue Disk + 0x81D00000 3 MiB DMA pool;
     * fits completely inside 32 MiB F1C100s as well as 64 MiB F1C200s!) */
    RAM (rwx) : ORIGIN = 0x81008000, LENGTH = 0x002F8000
    DMA (rw)  : ORIGIN = 0x81D00000, LENGTH = 0x00300000
}

__svc_stack_size = 0x4000;
__irq_stack_size = 0x4000;
__fiq_stack_size = 0x1000;
__abt_stack_size = 0x1000;
__und_stack_size = 0x1000;
__sys_stack_size = 0x4000;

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
        *(.rodata .rodata.* .gnu.linkonce.r.*)
    } > RAM

    .ARM.extab : { *(.ARM.extab* .gnu.linkonce.armextab.*) } > RAM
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
    __mmu_table_addr__ = 0x81004000;
}
