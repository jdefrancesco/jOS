; loader.asm - jOS stage 2 boot loader.
;
; 1. Check the CPU (long mode + 1 GiB pages), collect the E820 memory map
;    and enable A20.
; 2. Switch to long mode and run the C stage (entry.asm/main.c) that is
;    appended to this binary; it reads KERNEL.BIN from the FAT16 partition
;    with the ATA driver.
[BITS 16]
[ORG 0x7e00]

%include "boot.inc"

;============== Physical Memory Map ==============
;
; [ Kernel            ] - 0x200000   (loaded from KERNEL.BIN by the C stage)
; [ Loader C stage    ] - 0x100000   (copied from the end of this binary)
; [ Boot page tables  ] - 0x70000 .. 0x73fff
; [ Boot info / E820  ] - 0x20000
; [ Loader            ] - 0x7e00 .. 0xfa00
; [ Boot              ] - 0x7c00
; [ BIOS Data/Vectors ] - 0 ..
;
;=================================================

%define E820_SIGNATURE   0x534d4150
%define E820_ENTRY_SIZE  20
%define E820_MAX_ENTRIES 50
%define PML4_ADDR        0x70000
%define C_STAGE_ADDR     0x100000
%define C_STAGE_VADDR    0xffff800000100000

start:
    call check_cpu
    call get_memory_map
    call check_a20

; 80x25
set_vid_mode:
    mov ax, 3 ; Setup text mode
    int 0x10

    jmp enter_protected_mode

;------------------------------------------------------------------
; check_cpu: long mode and 1 GiB pages are both required.
;------------------------------------------------------------------
check_cpu:
    mov eax, 0x80000000
    cpuid
    cmp eax, 0x80000001
    jb .fail

    ; Check is long-mode is supported
    mov eax, 0x80000001
    cpuid
    test edx, (1<<29)
    jz .fail
    ; The boot page tables use 1 GiB pages.
    test edx, (1<<26)
    jz .fail
    ret
.fail:
    mov si, MsgCpu
    jmp fail

;------------------------------------------------------------------
; get_memory_map: E820 into the boot info block.
;------------------------------------------------------------------
get_memory_map:
    push es
    mov ax, BOOT_INFO_SEG
    mov es, ax
    mov dword[es:BI_E820_COUNT], 0
    mov di, BI_E820_ENTRIES
    xor ebx, ebx

.next:
    mov eax, 0xe820
    mov edx, E820_SIGNATURE
    mov ecx, E820_ENTRY_SIZE
    int 0x15
    jc .end_of_list
    cmp eax, E820_SIGNATURE
    jne .fail

    add di, E820_ENTRY_SIZE
    inc dword[es:BI_E820_COUNT]
    cmp dword[es:BI_E820_COUNT], E820_MAX_ENTRIES
    jae .done
    test ebx, ebx
    jnz .next
    jmp .done

.end_of_list:
    ; Carry on the first call means E820 is unsupported; later it ends the list.
    cmp dword[es:BI_E820_COUNT], 0
    je .fail

.done:
    pop es
    ret
.fail:
    pop es
    mov si, MsgE820
    jmp fail

;------------------------------------------------------------------
; check_a20: make sure 0x107c00 does not alias 0x7c00; try the fast
; A20 gate (port 0x92) if it does.
;------------------------------------------------------------------
check_a20:
    push es
    mov ax, 0xffff
    mov es, ax
    call a20_aliases
    jne .enabled
    in al, 0x92
    or al, 2
    and al, 0xfe                   ; never set the fast reset bit
    out 0x92, al
    call a20_aliases
    jne .enabled
    pop es
    mov si, MsgA20
    jmp fail
.enabled:
    pop es
    ret

; ZF set if writes to 0x7c00 show up at 0xffff:0x7c10 (= 0x107c00).
a20_aliases:
    mov word[ds:0x7c00], 0xa200 ; --> 0x7c00
    cmp word[es:0x7c10], 0xa200 ; --> 0x107c00
    jne .done
    mov word[ds:0x7c00], 0xb200
    cmp word[es:0x7c10], 0xb200
.done:
    ret

;------------------------------------------------------------------
; fail: print the NUL-terminated message at ds:si and halt.
;------------------------------------------------------------------
fail:
    mov ah, 0x0e
    xor bx, bx
.next:
    lodsb
    test al, al
    jz end
    int 0x10
    jmp .next

end:
    cli
    hlt
    jmp end

; Setup GDT/Protected Mode!!
enter_protected_mode:
    ; Setup GDT,IDT
    cli
    lgdt [gdt_32_ptr]
    lidt [idt_32_ptr]

    ; Enable protected mode
    mov eax, cr0
    or eax, 1
    mov cr0, eax

    jmp 8:pm_entry

; Protected Mode....
[BITS 32]

pm_entry:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov esp, 0x7c00


    ; The following is to setup
    ; setup and enable paging...
    cld
    mov edi, PML4_ADDR ; That is PML4 address.
    xor eax, eax
    mov ecx, 0x10000/4
    rep stosd


    ; Initial PageTable:
    ; ==========================
    ; Two mappings of the first 1 GiB of physical memory, both using a single
    ; 1 GiB page: identity (0 -> 0) so this code keeps running after paging is
    ; on, and 0xffff800000000000 -> 0 where the loader C stage and the kernel
    ; are linked.

    ; The lower set bits are attributes we need to assign for PML4. (RING0)
    mov dword[0x70000], 0x71003 ; 0b0...000(011) (Last three bits are UWP attributes.)
    ; PDPE
    mov dword[0x71000], 0b10000011 ; bit 7 is one indicating this is a 1GB page translation.

    ; Obtain nine bit index value
    mov eax, (0xffff800000000000>>39)
    and eax, 0x1ff
    mov dword[0x70000+eax*8], 0x72003
    mov dword[0x72000], 0b10000011

    lgdt [gdt_64_ptr]

    ; To enable 64 bit mode (bit 5 must be set which is PAE)
    mov eax, cr4
    or eax, (1 << 5)
    mov cr4, eax

    ; CR3 has physical address
    mov eax, PML4_ADDR ; still physical addresses. we need to map VM
    mov cr3, eax

    ; Enable Long Mode by setting bit eight in MSR
    mov ecx, 0xc0000080
    rdmsr
    or eax, (1<<8)
    wrmsr

    ; Enable paging by setting bit 31 in CR0
    mov eax, cr0
    or eax, (1<<31)
    mov cr0, eax

    ; Each entry is eight bytes and we jump to second entry (in GDT).
    ; This is why we preceeded the jmp label with 8.
    jmp 8:lm_entry

pend:
    hlt
    jmp pend

; Long mode entry... We are running in 64-bit mode now!
[BITS 64]

lm_entry:
    ; reset stack pointer
    mov rsp, 0x7c00

    ; Copy the C stage appended after this file up to 1 MiB.
    cld ; Make sure we are copying data in forward direction.
    mov rdi, C_STAGE_ADDR
    mov rsi, c_stage
    mov rcx, STAGE2_SECTORS*512 - (c_stage - start)
    rep movsb

    mov rax, C_STAGE_VADDR
    jmp rax

lm_end:
    hlt
    jmp lm_end


MsgCpu:       db "jOS loader: CPU lacks long mode or 1 GiB pages", 0
MsgE820:      db "jOS loader: E820 memory map unavailable", 0
MsgA20:       db "jOS loader: cannot enable A20", 0

gdt_32:
    dq 0
code_32:
    dw 0xffff
    dw 0
    db 0
    db 0x9a
    db 0xcf
    db 0
data_32:
    dw 0xffff
    dw 0
    db 0
    db 0x92
    db 0xcf
    db 0

gdt_32_len: equ $-gdt_32
gdt_32_ptr: dw gdt_32_len-1
            dd gdt_32
idt_32_ptr: dw 0
            dd 0


gdt_64:
    dq 0
    dq 0x0020980000000000
gdt_64_len: equ $-gdt_64

gdt_64_ptr: dw gdt_64_len - 1
            dd gdt_64

; The C stage binary is concatenated right here by the Makefile.
c_stage:
