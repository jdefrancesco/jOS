; loader.asm - jOS stage 2 boot loader.
;
; 1. Check the CPU (long mode + 1 GiB pages), collect the E820 memory map.
; 2. Copy the whole disk into RAM at RAMDISK_BASE through "unreal mode"
;    (real mode with a 4 GiB data segment limit) so the kernel can read the
;    FAT16 partition from memory without a disk driver.
; 3. Switch to long mode and run the C stage (entry.asm/main.c) that is
;    appended to this binary; it loads KERNEL.BIN from the ramdisk.
[BITS 16]
[ORG 0x7e00]

%include "boot.inc"

;============== Physical Memory Map ==============
;
; [ Ramdisk           ] - RAMDISK_BASE (16 MiB) .. + disk size
; [ Kernel            ] - 0x200000   (loaded from KERNEL.BIN by the C stage)
; [ Loader C stage    ] - 0x100000   (copied from the end of this binary)
; [ Boot page tables  ] - 0x70000 .. 0x73fff
; [ Disk bounce buffer] - 0x60000 .. 0x6c7ff
; [ Boot info / E820  ] - 0x20000
; [ Loader            ] - 0x7e00 .. 0xfa00
; [ Boot              ] - 0x7c00
; [ BIOS Data/Vectors ] - 0 ..
;
;=================================================

%define E820_SIGNATURE   0x534d4150
%define E820_ENTRY_SIZE  20
%define E820_MAX_ENTRIES 50
%define E820_TYPE_RAM    1
%define MBR_PART0        (0x7c00 + 0x1be)
%define BOUNCE_SEG       0x6000       ; BIOS reads land at 0x60000
%define BOUNCE_ADDR      0x60000
%define READ_CHUNK       100          ; sectors per BIOS read (< 64 KiB)
%define PML4_ADDR        0x70000
%define C_STAGE_ADDR     0x100000
%define C_STAGE_VADDR    0xffff800000100000

start:
    mov [DriveId], dl ; dl set from boot.asm

    call check_cpu
    call read_disk_size
    call get_memory_map
    call check_a20

; 80x25
set_vid_mode:
    mov ax, 3 ; Setup text mode
    int 0x10

    call load_ramdisk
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
; read_disk_size: disk size = end of partition 0 in the MBR at 0x7c00.
;------------------------------------------------------------------
read_disk_size:
    mov eax, [MBR_PART0 + 8]   ; start LBA
    add eax, [MBR_PART0 + 12]  ; + sector count
    jc .fail
    cmp eax, RAMDISK_MAX_SECTORS
    ja .fail
    mov [DiskSectors], eax
    ret
.fail:
    mov si, MsgPartition
    jmp fail

;------------------------------------------------------------------
; get_memory_map: E820 into the boot info block; also checks that a
; usable region covers [RAMDISK_BASE, RAMDISK_BASE + disk size).
;------------------------------------------------------------------
get_memory_map:
    push es
    mov ax, BOOT_INFO_SEG
    mov es, ax
    mov eax, [DiskSectors]
    mov [es:BI_RAMDISK_SECTORS], eax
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

    call check_ramdisk_region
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
    cmp byte[RamdiskFits], 1
    jne .no_room
    ret
.no_room:
    mov si, MsgMemory
    jmp fail
.fail:
    pop es
    mov si, MsgE820
    jmp fail

; es:di -> E820 entry {base:8, length:8, type:4}
check_ramdisk_region:
    cmp dword[es:di+16], E820_TYPE_RAM
    jne .no
    cmp dword[es:di+4], 0          ; base above 4 GiB
    jne .no
    mov eax, [es:di]               ; base
    cmp eax, RAMDISK_BASE
    ja .no
    cmp dword[es:di+12], 0         ; length of 4 GiB or more
    jne .yes
    add eax, [es:di+8]             ; region end
    jc .yes
    mov edx, [DiskSectors]
    shl edx, 9
    add edx, RAMDISK_BASE          ; ramdisk end
    cmp eax, edx
    jb .no
.yes:
    mov byte[RamdiskFits], 1
.no:
    ret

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
; load_ramdisk: copy LBA 0 .. DiskSectors-1 to RAMDISK_BASE.
;------------------------------------------------------------------
load_ramdisk:
    mov dword[ReadLba], 0
    mov dword[CopyDest], RAMDISK_BASE
.loop:
    mov eax, [DiskSectors]
    sub eax, [ReadLba]
    jz .done
    cmp eax, READ_CHUNK
    jbe .count_ok
    mov eax, READ_CHUNK
.count_ok:
    mov [ReadCount], ax
    call read_sectors
    ; The BIOS may have switched modes and reset our segment limits.
    ; Keep interrupts off until the copy is done so no handler can either.
    call enter_unreal
    call copy_bounce_buffer
    sti
    movzx eax, word[ReadCount]
    add [ReadLba], eax
    jmp .loop
.done:
    ret

read_sectors:
    mov si, ReadPacket
    mov word[si], 0x10
    mov ax, [ReadCount]
    mov [si+2], ax
    mov word[si+4], 0
    mov word[si+6], BOUNCE_SEG
    mov eax, [ReadLba]
    mov [si+8], eax
    mov dword[si+0xc], 0
    mov dl, [DriveId]
    mov ah, 0x42 ; We wan't to use disk extension service
    int 0x13
    jc .fail
    ret
.fail:
    mov si, MsgDisk
    jmp fail

; Copy ReadCount sectors from the bounce buffer to CopyDest (above 1 MiB).
copy_bounce_buffer:
    movzx ecx, word[ReadCount]
    shl ecx, 7                     ; sectors * 512 / 4 dwords
    mov esi, BOUNCE_ADDR
    mov edi, [CopyDest]
.copy:
    mov eax, [fs:esi]
    mov [fs:edi], eax
    add esi, 4
    add edi, 4
    dec ecx
    jnz .copy
    mov [CopyDest], edi
    ret

; Load fs with the flat 4 GiB data descriptor in protected mode, then drop
; back to real mode. fs keeps the cached 4 GiB limit with base 0.
; Returns with interrupts disabled.
enter_unreal:
    cli
    push eax
    push bx
    lgdt [gdt_32_ptr]
    mov eax, cr0
    or al, 1
    mov cr0, eax
    mov bx, 0x10
    mov fs, bx
    and al, 0xfe
    mov cr0, eax
    xor bx, bx
    mov fs, bx
    pop bx
    pop eax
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


DriveId: db 0
RamdiskFits: db 0
ReadCount: dw 0
DiskSectors: dd 0
ReadLba: dd 0
CopyDest: dd 0
ReadPacket: times 16 db 0

MsgCpu:       db "jOS loader: CPU lacks long mode or 1 GiB pages", 0
MsgPartition: db "jOS loader: bad partition table", 0
MsgE820:      db "jOS loader: E820 memory map unavailable", 0
MsgMemory:    db "jOS loader: not enough RAM for the ramdisk", 0
MsgA20:       db "jOS loader: cannot enable A20", 0
MsgDisk:      db "jOS loader: disk read error", 0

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
