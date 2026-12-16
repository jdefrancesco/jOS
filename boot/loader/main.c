/// @file
/// main.c - C stage of the jOS boot loader.
///
/// Runs in long mode on the boot page tables (first 1 GiB mapped at both 0
/// and KERN_BASE). Finds KERNEL.BIN on the FAT16 partition of the ATA boot
/// disk and reads it to KERNEL_LOAD_ADDR; entry.asm then jumps to it.
#include <stdint.h>

#include "../../ata.h"
#include "../../bootinfo.h"
#include "../../fat16.h"
#include "../../memory.h"
#include "../../print.h"

/// @brief Stop the CPU for good, with interrupts off.
static void halt_forever(void)
{
    for (;;) {
        __asm__ volatile("cli; hlt");
    }
}

/// @brief Say why the kernel cannot be loaded and halt. Never returns.
/// @param reason What went wrong.
static void fail(const char *reason)
{
    printk("jOS loader: %s\n", reason);
    halt_forever();
}

/// @brief Load KERNEL.BIN to KERNEL_LOAD_ADDR; called by entry.asm.
///
/// Returns only when the whole kernel is in memory; any failure halts
/// with a message.
void loader_main(void)
{
    struct fat16_disk_t disk = { ata_read, ata_init(), NULL }; // the loader only reads
    struct fat16_volume_t volume;
    struct fat16_dir_entry_t kernel;

    if (disk.sector_count == 0) {
        fail("no ATA boot disk found");
    }
    if (!fat16_mount(&volume, &disk)) {
        fail("no valid FAT16 partition on the boot disk");
    }

    int32_t index = fat16_find(&volume, KERNEL_FILE);
    if (index == FAT16_NOT_FOUND) {
        fail(KERNEL_FILE " not found");
    }
    if (index < 0 || !fat16_entry(&volume, (uint32_t)index, &kernel)) {
        fail("disk read error");
    }
    if (kernel.file_size == 0 || kernel.file_size > KERNEL_MAX_SIZE) {
        fail(KERNEL_FILE " has an invalid size");
    }

    int64_t copied = fat16_read(&volume, &kernel, 0, (void *)P2V(KERNEL_LOAD_ADDR), kernel.file_size);
    if (copied != (int64_t)kernel.file_size) {
        fail(KERNEL_FILE " is corrupt or unreadable");
    }
}
