OUTPUT_FORMAT("elf64-x86-64")
OUTPUT_ARCH(i386:x86-64)

PHDRS
{
    load    PT_LOAD    FILEHDR PHDRS FLAGS(5);
    dynamic PT_DYNAMIC FLAGS(4);
}

SECTIONS
{
    . = SIZEOF_HEADERS;

    .hash          : { *(.hash) }          :load
    .gnu.hash      : { *(.gnu.hash) }      :load
    .dynsym        : { *(.dynsym) }        :load
    .dynstr        : { *(.dynstr) }        :load
    .gnu.version   : { *(.gnu.version) }   :load
    .gnu.version_d : { *(.gnu.version_d) } :load
    .rodata        : { *(.rodata*) }       :load

    . = ALIGN(16);
    .text : { *(.text*) } :load

    . = ALIGN(8);
    .dynamic : { *(.dynamic) } :load :dynamic

    /DISCARD/ : { *(.comment) *(.note.GNU-stack) *(.eh_frame*) }
}
