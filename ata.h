#ifndef _ATA_H
#define _ATA_H

// ata - polled PIO access to the primary ATA master, 28-bit LBA.
//
// Used by the boot loader's C stage and by the kernel. Interrupts from the
// drive are disabled (nIEN); every transfer polls the status register.

#include <stdint.h>
#include <stdbool.h>

#define ATA_SECTOR_SIZE 512

// Detect the drive. Returns its size in sectors, or 0 if there is no ATA
// disk (reads then always fail).
uint32_t ata_init(void);

// Read count sectors starting at lba into buffer. Returns false, after
// printing why, if the range is off the disk or the drive reports an error
// or stops responding. Matches fat16_read_fn.
bool ata_read(uint32_t lba, uint32_t count, void *buffer);

// Write count sectors from buffer starting at lba, then flush the drive's
// write cache, so the data is on the medium when this returns true. Returns
// false, after printing why, if the range is off the disk or the drive
// reports an error or stops responding. Sectors before the failing one may
// already have been written.
bool ata_write(uint32_t lba, uint32_t count, const void *buffer);

#endif
