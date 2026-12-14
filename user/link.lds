OUTPUT_FORMAT("elf64-x86-64")
ENTRY(start)

SECTIONS
{
    /* User mode starts at 0x400000 (USER_BASE). start.o must come first. */
    . = 0x400000;
    .text : {
        *(.text .text.*)
    }

    /* -mcmodel=large puts objects over 64 KiB in .lrodata, .ldata and
       .lbss, so each is listed with its small counterpart. */
    .rodata : {
        *(.rodata .rodata.*)
        *(.lrodata .lrodata.*)
    }

    /* exec maps exactly the file, so .bss goes into the flat binary as
       zeros instead of a section of its own. */
    . = ALIGN(16);
    .data : {
        *(.data .data.*)
        *(.ldata .ldata.*)
        *(.bss .bss.*)
        *(COMMON)
        *(.lbss .lbss.*)
    }

    /DISCARD/ : {
        *(.comment)
        *(.note .note.*)
    }
}
