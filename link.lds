OUTPUT_FORMAT("elf64-x86-64")
ENTRY(start)

SECTIONS
{
    /* Load kernel at 0xffff800000200000 */
    . = 0xffff800000200000;
    .text : {
        *(.text .text.*)
    }

    /* -mcmodel=large puts objects over 64 KiB in .lrodata, .ldata and
       .lbss. They must land before end, where free memory starts. */
    .rodata : {
        *(.rodata .rodata.*)
        *(.lrodata .lrodata.*)
    }

    . = ALIGN(16);
    .data : {
        *(.data .data.*)
        *(.ldata .ldata.*)
    }

    .bss : {
        PROVIDE(bss_start = .);
        *(.bss .bss.*)
        *(COMMON)
        *(.lbss .lbss.*)
        PROVIDE(bss_end = .);
    }

    PROVIDE(end = .);

    /DISCARD/ : {
        *(.comment)
        *(.note .note.*)
    }
}
