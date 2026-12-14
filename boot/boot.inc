; boot.inc - layout constants shared by boot.asm and loader.asm.
;
; Keep the physical addresses in sync with bootinfo.h (used by the C side).

%define STAGE2_ADDR       0x7e00
%define STAGE2_SECTORS    62          ; everything between the MBR and the partition (LBA 63)

%define BOOT_INFO_SEG     0x2000      ; boot info block at 0x20000 (see bootinfo.h)
%define BI_E820_COUNT     0           ; dword: number of E820 entries
%define BI_RAMDISK_SECTORS 4          ; dword: sectors copied into the ramdisk
%define BI_E820_ENTRIES   8           ; E820 entries, 20 bytes each

%define RAMDISK_BASE      0x1000000   ; whole disk is copied here (16 MiB)
%define RAMDISK_MAX_SECTORS 131072    ; 64 MiB cap
