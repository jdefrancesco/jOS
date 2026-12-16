#ifndef _ATA_H
#define _ATA_H

/// @file
/// ata - polled PIO access to the primary ATA master, 28-bit LBA.
///
/// Used by the boot loader's C stage and by the kernel. Interrupts from the
/// drive are disabled (nIEN); every transfer polls the status register.

#include <stdint.h>
#include <stdbool.h>

#define ATA_SECTOR_SIZE 512

/// @brief Detect the drive.
/// @return Its size in sectors, or 0 if there is no ATA disk (reads then
///         always fail).
uint32_t ata_init(void);

/// @brief Read count sectors starting at lba into buffer. Matches
///        fat16_read_fn.
/// @param lba First sector.
/// @param count Number of sectors.
/// @param[out] buffer Room for count sectors.
/// @return false, after printing why, if the range is off the disk or the
///         drive reports an error or stops responding.
bool ata_read(uint32_t lba, uint32_t count, void *buffer);

/// @brief Write count sectors from buffer starting at lba, then flush the
///        drive's write cache. Matches fat16_write_fn.
///
/// The data is on the medium when this returns true.
/// @param lba First sector.
/// @param count Number of sectors.
/// @param buffer count sectors of data.
/// @return false, after printing why, if the range is off the disk or the
///         drive reports an error or stops responding. Sectors before the
///         failing one may already have been written.
bool ata_write(uint32_t lba, uint32_t count, const void *buffer);

#endif
