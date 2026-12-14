; entry.asm - long mode entry of the loader's C stage.
;
; loader.asm copies this stage to 1 MiB and jumps here; it is linked at
; 0xffff800000100000 (see link.lds) and runs on the boot page tables.
Section .text

extern loader_main
extern bss_start
extern bss_end

global start

%define LOADER_STACK_TOP 0xffff800000200000
%define KERNEL_ENTRY     0xffff800000200000

start:
    mov rsp, LOADER_STACK_TOP

    ; objcopy -O binary drops .bss, so clear it ourselves.
    cld
    mov rdi, bss_start
    mov rcx, bss_end
    sub rcx, rdi
    xor eax, eax
    rep stosb

    call loader_main

    ; loader_main only returns once KERNEL.BIN is in place.
    mov rax, KERNEL_ENTRY
    jmp rax
