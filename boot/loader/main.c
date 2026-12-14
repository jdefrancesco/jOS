// main.c - C stage of the jOS boot loader.
//
// Runs in long mode on the boot page tables (first 1 GiB mapped at both 0
// and KERN_BASE). loader.asm has already copied the whole disk to
// RAMDISK_BASE; here we find KERNEL.BIN on its FAT16 partition and copy it
// to KERNEL_LOAD_ADDR. entry.asm then jumps to it.
#include <stdint.h>

#include "../../bootinfo.h"
#include "../../fat16.h"
#include "../../memory.h"
#include "../../print.h"

static void halt_forever(void)
{
    for (;;) {
        __asm__ volatile("cli; hlt");
    }
}

static void fail(const char *reason)
{
    printk("jOS loader: %s\n", reason);
    halt_forever();
}

void loader_main(void)
{
    const struct boot_info_t *info = (const struct boot_info_t *)P2V(BOOT_INFO_ADDR);
    uint64_t disk_size = (uint64_t)info->ramdisk_sectors * SECTOR_SIZE;
    struct fat16_volume_t volume;

    if (!fat16_mount(&volume, (const uint8_t *)P2V(RAMDISK_BASE), disk_size)) {
        fail("no valid FAT16 partition on the boot disk");
    }

    int32_t index = fat16_find(&volume, KERNEL_FILE);
    if (index == FAT16_NOT_FOUND) {
        fail(KERNEL_FILE " not found");
    }

    const struct fat16_dir_entry_t *kernel = fat16_entry(&volume, (uint32_t)index);
    if (kernel->file_size == 0 || kernel->file_size > KERNEL_MAX_SIZE) {
        fail(KERNEL_FILE " has an invalid size");
    }

    int64_t copied = fat16_read(&volume, kernel, 0, (void *)P2V(KERNEL_LOAD_ADDR), kernel->file_size);
    if (copied != (int64_t)kernel->file_size) {
        fail(KERNEL_FILE " is corrupt");
    }
}
