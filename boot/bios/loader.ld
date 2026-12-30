OUTPUT_FORMAT(elf64-x86-64)
ENTRY(start)
SECTIONS {
    . = 0x8000;
    .text : { KEEP(*(.entry)) *(.text*) }
    .rodata : { *(.rodata*) }
    .data : { *(.data*) }
    .bss : { *(.bss*) *(COMMON) }
    ASSERT(. <= 0x10000, "BIOS stage two exceeds 32 KiB")
    /DISCARD/ : { *(.note*) *(.eh_frame*) *(.comment*) }
}
