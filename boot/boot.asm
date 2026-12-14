; boot.asm - jOS master boot record.
;
; Loads the stage 2 loader (LBA 1 .. STAGE2_SECTORS) to STAGE2_ADDR and jumps
; to it with the BIOS drive number in dl. The partition table is left empty
; here; tools/mkimg.py fills it in when it builds the disk image.
[BITS 16]
[ORG 0x7C00]

%include "boot.inc"

start:
    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7c00
    sti

test_disk_extension:
    mov [DriveId], dl
    mov ah, 0x41
    mov bx, 0x55aa
    int 0x13
    jc not_supported ; carry flag will be set if it isn't supported
    cmp bx, 0xaa55
    jne not_supported

load_loader:
    mov si, ReadPacket ; Fill data structure.
    mov word[si], 0x10
    mov word[si+2], STAGE2_SECTORS
    mov word[si+4], STAGE2_ADDR
    mov word[si+6], 0
    mov dword[si+8], 1
    mov dword[si+0xc], 0
    mov dl, [DriveId]
    mov ah, 0x42 ; We wan't to use disk extension service
    int 0x13
    jc read_error

    mov dl, [DriveId]
    jmp STAGE2_ADDR ; jump to code

read_error:
not_supported:
    mov ah, 0x13 ; we want to print
    mov al, 1
    mov bx, 0xa ; print bright green
    xor dx, dx
    mov bp, Message ; string to print
    mov cx, MessageLen ; length of string
    int 0x10 ; invoke BIOS

_end:
    hlt
    jmp _end

DriveId:    db 0
Message: db "We have error in boot process."
MessageLen: equ $-Message
ReadPacket: times 16 db 0

times (0x1be-($-$$)) db 0
    times (16*4) db 0      ; partition table, filled in by tools/mkimg.py

    db 0x55                ; MBR boot signature
    db 0xAA
