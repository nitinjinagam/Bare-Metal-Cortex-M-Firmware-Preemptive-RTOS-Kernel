/* Linker script for LM3S6965 (Cortex-M3) under QEMU */

ENTRY(Reset_Handler)

MEMORY
{
    FLASH (rx)  : ORIGIN = 0x00000000, LENGTH = 256K
    RAM   (rwx) : ORIGIN = 0x20000000, LENGTH = 64K
}

/* Stack and heap configuration */
_min_stack_size = 2K;  /* Minimum Main Stack Pointer (MSP) stack size */
_estack = ORIGIN(RAM) + LENGTH(RAM); /* Top of RAM (Main Stack Pointer (MSP) initial value) */

SECTIONS
{
    /* Vector table at the very beginning of Flash */
    .isr_vector :
    {
        . = ALIGN(4);
        KEEP(*(.isr_vector))
        . = ALIGN(4);
    } > FLASH

    /* Program code and read-only data */
    .text :
    {
        . = ALIGN(4);
        _stext = .;
        *(.text)
        *(.text*)
        *(.rodata)
        *(.rodata*)
        . = ALIGN(4);
        _etext = .;
    } > FLASH

    /* Load address of initialized data in Flash */
    _sidata = LOADADDR(.data);

    /* Initialized data section loaded into RAM at boot */
    .data :
    {
        . = ALIGN(4);
        _sdata = .;
        *(.data)
        *(.data*)
        . = ALIGN(4);
        _edata = .;
    } > RAM AT > FLASH

    /* Uninitialized data section (zero-initialized at boot) */
    .bss :
    {
        . = ALIGN(4);
        _sbss = .;
        *(.bss)
        *(.bss*)
        *(COMMON)
        . = ALIGN(4);
        _ebss = .;
    } > RAM

    /* Reserved region for task stacks in RAM (for later milestones) */
    .task_stacks (NOLOAD) :
    {
        . = ALIGN(8);
        _stask_stacks = .;
        . += 16K; /* Reserve 16KB for static task stacks */
        _etask_stacks = .;
    } > RAM

    /* User stack check to ensure RAM has enough space for Main Stack Pointer (MSP) */
    ._check_stack :
    {
        . = ALIGN(8);
        . += _min_stack_size;
        . = ALIGN(8);
    } > RAM

    /* Discard unused sections */
    /DISCARD/ :
    {
        *(.note*)
        *(.comment*)
        *(.ARM.attributes)
    }
}
