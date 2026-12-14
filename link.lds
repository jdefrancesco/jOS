OUTPUT_FORMAT("elf64-x86-64")
ENTRY(start)

SECTIONS
{
    /* Load kernel at 0xffff800000200000 */
    . = 0xffff800000200000;
    .text : {
        *(.text .text.*)
    }

    .rodata : {
        *(.rodata .rodata.*)
    }

    . = ALIGN(16);
    .data : {
        *(.data .data.*)
    }

    .bss : {
        PROVIDE(bss_start = .);
        *(.bss .bss.*)
        *(COMMON)
        PROVIDE(bss_end = .);
    }

    PROVIDE(end = .);

    /DISCARD/ : {
        *(.comment)
        *(.note .note.*)
    }
}
