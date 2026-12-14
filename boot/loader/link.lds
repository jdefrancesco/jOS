OUTPUT_FORMAT("elf64-x86-64")
ENTRY(start)

SECTIONS
{
    /* loader.asm copies the C stage to physical 1 MiB. */
    . = 0xffff800000100000;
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

    /DISCARD/ : {
        *(.comment)
        *(.note .note.*)
    }
}
