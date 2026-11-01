/* The browser uses a custom entry point instead of the hosted CRT. Give its
 * startup code the complete, terminated frame table needed by libgcc's static
 * exception unwinder. Keep the default ELF linker layout for other sections. */
SECTIONS
{
    .eh_frame ALIGN(8) :
    {
        __browser_eh_frame_start = .;
        KEEP(*(.eh_frame))
        KEEP(*(.eh_frame.*))
        LONG(0)
    }
}
INSERT AFTER .rodata;
