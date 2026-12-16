/// @file
/// ata.c - polled PIO driver for the primary ATA master (LBA28).
#include "ata.h"
#include "io.h"
#include "print.h"

// Primary bus registers.
#define ATA_DATA         0x1F0
#define ATA_ERROR        0x1F1
#define ATA_SECTOR_COUNT 0x1F2
#define ATA_LBA_LOW      0x1F3
#define ATA_LBA_MID      0x1F4
#define ATA_LBA_HIGH     0x1F5
#define ATA_DRIVE        0x1F6
#define ATA_STATUS       0x1F7 // read
#define ATA_COMMAND      0x1F7 // write
#define ATA_CONTROL      0x3F6 // write: device control; read: alternate status

#define STATUS_ERR 0x01
#define STATUS_DRQ 0x08 // data ready to transfer
#define STATUS_DF  0x20 // drive fault
#define STATUS_BSY 0x80
#define STATUS_FLOATING 0xFF // nothing attached to the bus
#define CONTROL_NIEN 0x02    // no interrupts from the drive
#define CONTROL_SRST 0x04    // software reset of the drives on the bus

#define CMD_READ_SECTORS  0x20
#define CMD_WRITE_SECTORS 0x30
#define CMD_FLUSH_CACHE   0xE7
#define CMD_IDENTIFY      0xEC

#define DRIVE_MASTER_LBA 0xE0 // master, LBA addressing; low nibble = LBA 24-27
#define LBA28_LIMIT (1u << 28)
#define MAX_SECTORS_PER_COMMAND 255 // the sector count register is 8 bits
#define WORDS_PER_SECTOR (ATA_SECTOR_SIZE / 2)
#define IDENTIFY_LBA28_SECTORS 60 // words 60-61: addressable sectors
// Delays count alternate-status reads, each of which takes at least ~100 ns.
#define SETTLE_READS 4            // 400 ns after selecting a drive or a command
#define RESET_HOLD_READS 50       // SRST must stay set for 5 us
#define RESET_RECOVERY_READS 20000 // 2 ms before status is valid after a reset
#define POLL_LIMIT 1000000        // status reads before giving up

static uint32_t disk_sectors;

/// @brief Wait by reading the alternate status, which has no side effects.
/// @param reads Number of reads, each taking at least ~100 ns.
static void delay_reads(uint32_t reads)
{
    for (uint32_t i = 0; i < reads; i++) {
        (void)in_byte(ATA_CONTROL);
    }
}

/// @brief Wait the 400 ns the drive needs before the status register means
///        anything.
static void settle(void)
{
    delay_reads(SETTLE_READS);
}

/// @brief Wait for the drive to finish (BSY clear) and, with want_data, to
///        have a sector ready.
/// @param want_data Also wait for DRQ.
/// @param[out] status The last status read.
/// @return false on an error, a drive fault or a timeout.
static bool wait_drive(bool want_data, uint8_t *status)
{
    for (uint32_t i = 0; i < POLL_LIMIT; i++) {
        *status = in_byte(ATA_STATUS);
        if (*status & STATUS_BSY) {
            continue;
        }
        if (*status & (STATUS_ERR | STATUS_DF)) {
            return false;
        }
        if (!want_data || (*status & STATUS_DRQ)) {
            return true;
        }
    }
    return false;
}

/// @brief Software reset of the drives on the bus.
///
/// Aborts whatever the drive was doing, which a failed or timed-out command
/// can leave half done (busy, or holding unread data).
/// @return false, after printing why, if the drive does not recover.
static bool reset_drive(void)
{
    uint8_t status;

    out_byte(ATA_CONTROL, CONTROL_SRST | CONTROL_NIEN);
    delay_reads(RESET_HOLD_READS);
    out_byte(ATA_CONTROL, CONTROL_NIEN);
    delay_reads(RESET_RECOVERY_READS);
    if (!wait_drive(false, &status)) {
        printk("[ata] drive did not recover from a reset: status %x\n", (uint64_t)status);
        return false;
    }
    return true;
}

/// @brief Make sure the drive is idle before a command is written to it.
///
/// Idle means not busy, no error and no data waiting. Anything else is left
/// over from a failure, so the drive is reset.
/// @return false if the drive is not idle even after a reset.
static bool ready_for_command(void)
{
    uint8_t status;

    if (wait_drive(false, &status) && !(status & STATUS_DRQ)) {
        return true;
    }
    printk("[ata] drive not ready (status %x), resetting it\n", (uint64_t)status);
    return reset_drive();
}

/// @brief Select the master in LBA mode and load the address and sector
///        count registers.
/// @param lba First sector of the command.
/// @param count Sector count register value (0 means 256).
static void select_lba(uint32_t lba, uint8_t count)
{
    out_byte(ATA_DRIVE, (uint8_t)(DRIVE_MASTER_LBA | ((lba >> 24) & 0x0F)));
    settle();
    out_byte(ATA_SECTOR_COUNT, count);
    out_byte(ATA_LBA_LOW, (uint8_t)lba);
    out_byte(ATA_LBA_MID, (uint8_t)(lba >> 8));
    out_byte(ATA_LBA_HIGH, (uint8_t)(lba >> 16));
}

uint32_t ata_init(void)
{
    uint16_t identify[WORDS_PER_SECTOR];
    uint8_t status;

    disk_sectors = 0;
    out_byte(ATA_CONTROL, CONTROL_NIEN);
    if (in_byte(ATA_STATUS) == STATUS_FLOATING) {
        return 0; // nothing on the bus
    }
    // Registers written while the drive is busy (e.g. spinning up) are lost.
    if (!wait_drive(false, &status)) {
        return 0;
    }
    select_lba(0, 0);
    out_byte(ATA_COMMAND, CMD_IDENTIFY);
    settle();

    status = in_byte(ATA_STATUS);
    if (status == 0 || status == STATUS_FLOATING) {
        return 0; // no drive
    }
    // ATAPI and SATA devices answer IDENTIFY with a signature here instead.
    if (!wait_drive(false, &status) || in_byte(ATA_LBA_MID) != 0 || in_byte(ATA_LBA_HIGH) != 0 ||
        !wait_drive(true, &status)) {
        return 0;
    }
    in_words(ATA_DATA, identify, WORDS_PER_SECTOR);

    disk_sectors = identify[IDENTIFY_LBA28_SECTORS] |
                   ((uint32_t)identify[IDENTIFY_LBA28_SECTORS + 1] << 16);
    if (disk_sectors > LBA28_LIMIT) {
        disk_sectors = LBA28_LIMIT;
    }
    return disk_sectors;
}

/// @brief Check that a transfer lies on the disk.
/// @param what "read" or "write", for the message.
/// @param lba First sector.
/// @param count Number of sectors.
/// @return true if the whole range is on the disk; otherwise says so and is
///         false.
static bool on_disk(const char *what, uint32_t lba, uint32_t count)
{
    if (lba < disk_sectors && count <= disk_sectors - lba) {
        return true;
    }
    printk("[ata] %s of %u sectors at LBA %u is off the disk\n", what, (uint64_t)count,
           (uint64_t)lba);
    return false;
}

/// @brief Report a failed command with the drive's registers, then reset the
///        drive so the next command starts clean.
/// @param what What failed, for the message.
/// @param lba Sector the command was at.
/// @param status The last status read.
/// @return false, always.
static bool command_failed(const char *what, uint32_t lba, uint8_t status)
{
    printk("[ata] %s at LBA %u failed: status %x, error %x\n", what, (uint64_t)lba,
           (uint64_t)status, (uint64_t)in_byte(ATA_ERROR));
    (void)reset_drive();
    return false;
}

/// @brief Wait until the drive is ready to transfer the sector at lba.
/// @param what "read" or "write", for the message.
/// @param lba The sector.
/// @return false, after reporting the failure, if it does not get ready.
static bool sector_ready(const char *what, uint32_t lba)
{
    uint8_t status;

    settle();
    if (!wait_drive(true, &status)) {
        return command_failed(what, lba, status);
    }
    return true;
}

/// @brief Wait until the drive has finished with lba: stored a written
///        sector, or completed a command that moves no data.
/// @param what What is being waited for, for the message.
/// @param lba The sector.
/// @return false, after reporting the failure, if the drive does not finish
///         cleanly.
static bool sector_done(const char *what, uint32_t lba)
{
    uint8_t status;

    settle();
    if (!wait_drive(false, &status)) {
        return command_failed(what, lba, status);
    }
    return true;
}

/// @brief How many of count sectors one command can move.
/// @param count Sectors left to transfer.
/// @return count, capped at MAX_SECTORS_PER_COMMAND.
static uint32_t batch_size(uint32_t count)
{
    return count < MAX_SECTORS_PER_COMMAND ? count : MAX_SECTORS_PER_COMMAND;
}

/// @brief Send command for batch sectors from lba.
/// @param command CMD_READ_SECTORS or CMD_WRITE_SECTORS.
/// @param lba First sector.
/// @param batch Number of sectors, at most MAX_SECTORS_PER_COMMAND.
/// @return false if the drive is not ready for a command.
static bool start_transfer(uint8_t command, uint32_t lba, uint32_t batch)
{
    if (!ready_for_command()) {
        return false;
    }
    select_lba(lba, (uint8_t)batch);
    out_byte(ATA_COMMAND, command);
    return true;
}

/// @brief Have the drive move its write cache onto the medium.
/// @param lba Only for the message: the first sector of the write being
///        flushed.
/// @return false if the flush fails.
static bool flush_cache(uint32_t lba)
{
    if (!ready_for_command()) {
        return false;
    }
    select_lba(0, 0); // FLUSH CACHE takes no address; this selects the master
    out_byte(ATA_COMMAND, CMD_FLUSH_CACHE);
    return sector_done("cache flush for write", lba);
}

bool ata_read(uint32_t lba, uint32_t count, void *buffer)
{
    uint8_t *out = buffer;

    if (!on_disk("read", lba, count)) {
        return false;
    }
    while (count > 0) {
        uint32_t batch = batch_size(count);

        if (!start_transfer(CMD_READ_SECTORS, lba, batch)) {
            return false;
        }
        for (uint32_t i = 0; i < batch; i++) {
            if (!sector_ready("read", lba + i)) {
                return false;
            }
            in_words(ATA_DATA, out, WORDS_PER_SECTOR);
            out += ATA_SECTOR_SIZE;
        }
        lba += batch;
        count -= batch;
    }
    return true;
}

bool ata_write(uint32_t lba, uint32_t count, const void *buffer)
{
    const uint8_t *in = buffer;
    const uint32_t first = lba;

    if (!on_disk("write", lba, count)) {
        return false;
    }
    while (count > 0) {
        uint32_t batch = batch_size(count);

        if (!start_transfer(CMD_WRITE_SECTORS, lba, batch)) {
            return false;
        }
        for (uint32_t i = 0; i < batch; i++) {
            if (!sector_ready("write", lba + i)) {
                return false;
            }
            out_words(ATA_DATA, in, WORDS_PER_SECTOR);
            in += ATA_SECTOR_SIZE;
            // A write error shows up only after the drive has taken the data.
            if (!sector_done("write", lba + i)) {
                return false;
            }
        }
        lba += batch;
        count -= batch;
    }
    return flush_cache(first);
}
