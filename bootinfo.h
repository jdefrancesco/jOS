#ifndef _BOOTINFO_H
#define _BOOTINFO_H

// Physical layout shared by the boot loader and the kernel.
// Keep in sync with boot/boot.inc.

#include <stdint.h>

#define BOOT_INFO_ADDR    0x20000
#define RAMDISK_BASE      0x1000000
#define KERNEL_LOAD_ADDR  0x200000
#define KERNEL_MAX_SIZE   0x100000
#define KERNEL_FILE       "KERNEL.BIN"
#define E820_MAX_ENTRIES  50
#define SECTOR_SIZE       512

// Memory map provided to us by BIOS/EFI.
struct e820_t {
    uint64_t address;
    uint64_t length;
    uint32_t type;
} __attribute__((packed));

// Written by boot/loader/loader.asm at BOOT_INFO_ADDR.
struct boot_info_t {
    uint32_t e820_count;
    uint32_t ramdisk_sectors;
    struct e820_t e820[];
} __attribute__((packed));

#endif
