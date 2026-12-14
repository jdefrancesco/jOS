// Host unit tests for ata.c against a simulated primary-bus ATA drive.
//
// The fake drive implements the port I/O functions ata.c calls (io.h) and
// models the parts of the ATA protocol the driver relies on: BSY/DRQ/ERR
// status, register writes ignored while the drive is busy, IDENTIFY, READ
// and WRITE SECTORS (count 0 = 256), a write cache emptied by FLUSH CACHE,
// software reset, and injected faults.
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../ata.h"
#include "../io.h"
#include "../print.h"

#define SECTOR 512
#define WORDS_PER_SECTOR (SECTOR / 2)
#define DISK_SECTORS 1024
#define LBA28_SECTORS (1u << 28)
#define NO_FAILURE UINT32_MAX
#define MAX_COMMANDS 16
#define SPIN_UP_READS 1000  // status reads a drive stays busy for
#define COMMIT_READS 10     // busy after taking a sector or flushing: longer than the driver's 400 ns settle

// Ports and bits, as the ATA spec defines them.
#define PORT_DATA     0x1F0
#define PORT_ERROR    0x1F1
#define PORT_COUNT    0x1F2
#define PORT_LBA_LOW  0x1F3
#define PORT_LBA_MID  0x1F4
#define PORT_LBA_HIGH 0x1F5
#define PORT_DRIVE    0x1F6
#define PORT_STATUS   0x1F7
#define PORT_CONTROL  0x3F6
#define ST_ERR  0x01
#define ST_DRQ  0x08
#define ST_DRDY 0x40
#define ST_BSY  0x80
#define CTL_NIEN 0x02
#define CTL_SRST 0x04
#define ERR_ABRT 0x04
#define ERR_UNC  0x40
#define CMD_READ 0x20
#define CMD_WRITE 0x30
#define CMD_FLUSH 0xE7
#define CMD_IDENTIFY 0xEC
#define DRIVE_LBA_MASTER 0xE0
#define ATAPI_MID 0x14
#define ATAPI_HIGH 0xEB

static int checks;
static int failures;

#define CHECK(cond) do {                                                \
    checks++;                                                           \
    if (!(cond)) {                                                      \
        failures++;                                                     \
        fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                                   \
} while (0)

static uint8_t disk_bytes[DISK_SECTORS * SECTOR];

static struct {
    // Configuration.
    uint8_t absent_status;  // what the bus reads with no drive (0xFF or 0)
    bool present;
    bool atapi;             // IDENTIFY aborts with the packet signature
    uint32_t sectors;       // reported by IDENTIFY
    uint32_t fail_lba;      // this sector fails with ERR: a read before sending
                            // its data, a write after taking it
    uint32_t busy_reads;    // status reads left before BSY clears
    bool hung;              // BSY until a software reset
    bool hang_on_read;      // a READ command hangs the drive
    bool hang_on_write;     // a WRITE command hangs the drive
    bool fail_flush;        // FLUSH CACHE fails with ERR
    bool dead;              // BSY forever, even after a reset
    // Registers and transfer state.
    uint8_t drive, count, lba_low, lba_mid, lba_high, control;
    uint8_t status, error;
    bool identify_ready;
    bool writing;           // the transfer in progress is a WRITE
    uint32_t next_lba, left;
    uint32_t cached_sectors; // written, but not yet flushed to the medium
    // Observations.
    uint32_t reads_issued;
    uint32_t read_batch[MAX_COMMANDS];
    uint32_t writes_issued;
    uint32_t write_batch[MAX_COMMANDS];
    uint32_t flushes;
    uint32_t resets;
    uint8_t error_seen;       // last error register value the driver read
    uint32_t ignored_writes;  // written while busy: lost on real hardware
    uint32_t protocol_errors; // data read with nothing to transfer, etc.
} dev;

static int printk_calls;

int printk(const char *format, ...)
{
    (void)format;
    printk_calls++;
    return 0;
}

static void reset_fake(uint32_t sectors)
{
    memset(&dev, 0, sizeof(dev));
    dev.absent_status = 0xFF;
    dev.present = true;
    dev.sectors = sectors;
    dev.fail_lba = NO_FAILURE;
    dev.status = ST_DRDY;
    printk_calls = 0;
}

static bool is_busy(void)
{
    return dev.dead || dev.hung || dev.busy_reads > 0;
}

static uint8_t read_status(void)
{
    if (dev.dead || dev.hung) {
        return ST_BSY;
    }
    if (dev.busy_reads > 0) {
        dev.busy_reads--;
        return ST_BSY;
    }
    return dev.status;
}

// End the transfer in progress with an error.
static void fail_transfer(uint8_t error)
{
    dev.status = ST_DRDY | ST_ERR;
    dev.error = error;
    dev.left = 0;
}

// Status after a sector was transferred (or a command started).
static void next_sector_status(void)
{
    if (dev.left == 0) {
        dev.status = ST_DRDY;
    } else if (!dev.writing && dev.next_lba == dev.fail_lba) {
        fail_transfer(ERR_UNC);
    } else {
        dev.status = ST_DRDY | ST_DRQ;
    }
}

static void record_command(uint32_t *issued, uint32_t *batches, uint32_t count)
{
    if (*issued < MAX_COMMANDS) {
        batches[*issued] = count;
    }
    (*issued)++;
}

// READ or WRITE SECTORS.
static void start_transfer(bool writing)
{
    uint32_t count = dev.count == 0 ? 256 : dev.count;

    if (writing) {
        record_command(&dev.writes_issued, dev.write_batch, count);
    } else {
        record_command(&dev.reads_issued, dev.read_batch, count);
    }
    dev.writing = writing;
    dev.next_lba = ((uint32_t)(dev.drive & 0x0F) << 24) | ((uint32_t)dev.lba_high << 16) |
                   ((uint32_t)dev.lba_mid << 8) | dev.lba_low;
    dev.left = count;
    dev.error = 0;
    if (writing ? dev.hang_on_write : dev.hang_on_read) {
        dev.hung = true;
        return;
    }
    if ((dev.drive & DRIVE_LBA_MASTER) != DRIVE_LBA_MASTER ||
        (uint64_t)dev.next_lba + count > DISK_SECTORS) {
        fail_transfer(ERR_ABRT);
        return;
    }
    next_sector_status();
}

static void start_flush(void)
{
    dev.flushes++;
    dev.error = 0;
    if (dev.fail_flush) {
        dev.status = ST_DRDY | ST_ERR;
        dev.error = ERR_ABRT;
        return;
    }
    dev.cached_sectors = 0;
    dev.busy_reads = COMMIT_READS;
    dev.status = ST_DRDY;
}

static void start_identify(void)
{
    if (dev.atapi) {
        dev.status = ST_DRDY | ST_ERR;
        dev.error = ERR_ABRT;
        dev.lba_mid = ATAPI_MID;
        dev.lba_high = ATAPI_HIGH;
        return;
    }
    dev.identify_ready = true;
    dev.writing = false;
    dev.status = ST_DRDY | ST_DRQ;
}

static void software_reset(void)
{
    dev.resets++;
    dev.hung = false;
    dev.busy_reads = 0;
    dev.identify_ready = false;
    dev.writing = false;
    dev.left = 0;
    dev.error = 0;
    dev.status = ST_DRDY;
}

void out_byte(uint16_t port, uint8_t value)
{
    if (port == PORT_CONTROL) {
        if ((dev.control & CTL_SRST) && !(value & CTL_SRST)) {
            software_reset();
        }
        dev.control = value;
        return;
    }
    if (!dev.present) {
        return;
    }
    if (is_busy()) {
        dev.ignored_writes++;
        return;
    }
    switch (port) {
    case PORT_DRIVE:    dev.drive = value; break;
    case PORT_COUNT:    dev.count = value; break;
    case PORT_LBA_LOW:  dev.lba_low = value; break;
    case PORT_LBA_MID:  dev.lba_mid = value; break;
    case PORT_LBA_HIGH: dev.lba_high = value; break;
    case PORT_STATUS:
        if (value == CMD_READ || value == CMD_WRITE) {
            start_transfer(value == CMD_WRITE);
        } else if (value == CMD_FLUSH) {
            start_flush();
        } else if (value == CMD_IDENTIFY) {
            start_identify();
        } else {
            dev.protocol_errors++;
        }
        break;
    default:
        dev.protocol_errors++;
    }
}

uint8_t in_byte(uint16_t port)
{
    if (!dev.present) {
        return dev.absent_status;
    }
    switch (port) {
    case PORT_STATUS:
    case PORT_CONTROL:  return read_status();
    case PORT_ERROR:
        dev.error_seen = dev.error;
        return dev.error;
    case PORT_LBA_MID:  return dev.lba_mid;
    case PORT_LBA_HIGH: return dev.lba_high;
    default:
        dev.protocol_errors++;
        return 0;
    }
}

static void fill_identify(uint16_t *words)
{
    memset(words, 0, SECTOR);
    words[60] = (uint16_t)dev.sectors;
    words[61] = (uint16_t)(dev.sectors >> 16);
}

void in_words(uint16_t port, void *buffer, uint32_t count)
{
    if (port != PORT_DATA || count != WORDS_PER_SECTOR || is_busy() ||
        !(dev.status & ST_DRQ) || dev.writing) {
        dev.protocol_errors++;
        return;
    }
    if (dev.identify_ready) {
        fill_identify(buffer);
        dev.identify_ready = false;
        dev.status = ST_DRDY;
        return;
    }
    memcpy(buffer, disk_bytes + (uint64_t)dev.next_lba * SECTOR, SECTOR);
    dev.next_lba++;
    dev.left--;
    next_sector_status();
}

// The drive takes a sector, then stays busy while it stores it in its cache.
// A failure shows up after the data, as on real drives.
void out_words(uint16_t port, const void *buffer, uint32_t count)
{
    uint32_t lba = dev.next_lba;

    if (port != PORT_DATA || count != WORDS_PER_SECTOR || is_busy() ||
        !(dev.status & ST_DRQ) || !dev.writing) {
        dev.protocol_errors++;
        return;
    }
    dev.busy_reads = COMMIT_READS;
    if (lba == dev.fail_lba) {
        fail_transfer(ERR_UNC);
        return;
    }
    memcpy(disk_bytes + (uint64_t)lba * SECTOR, buffer, SECTOR);
    dev.cached_sectors++;
    dev.next_lba++;
    dev.left--;
    next_sector_status();
}

// ---------------------------------------------------------------------------

static bool sectors_match(const uint8_t *buf, uint32_t lba, uint32_t count)
{
    return memcmp(buf, disk_bytes + (uint64_t)lba * SECTOR, (size_t)count * SECTOR) == 0;
}

// A fresh fake drive of the given size, detected by ata_init.
static void attach_disk(uint32_t sectors)
{
    reset_fake(sectors);
    CHECK(ata_init() == sectors);
}

static void test_identify_reports_the_disk_size(void)
{
    reset_fake(DISK_SECTORS);
    CHECK(ata_init() == DISK_SECTORS);
    CHECK(dev.protocol_errors == 0);
    CHECK(dev.ignored_writes == 0);
}

static void test_identify_caps_the_size_at_lba28(void)
{
    reset_fake(LBA28_SECTORS * 2);
    CHECK(ata_init() == LBA28_SECTORS);
}

static void test_no_drive_is_reported_as_zero(void)
{
    uint8_t buf[SECTOR];

    reset_fake(DISK_SECTORS);
    dev.present = false;  // floating bus
    CHECK(ata_init() == 0);
    CHECK(!ata_read(0, 1, buf));

    reset_fake(DISK_SECTORS);
    dev.present = false;
    dev.absent_status = 0;  // some controllers read 0 with no device
    CHECK(ata_init() == 0);
}

static void test_packet_devices_are_not_disks(void)
{
    uint8_t buf[SECTOR];

    reset_fake(DISK_SECTORS);
    dev.atapi = true;
    CHECK(ata_init() == 0);
    CHECK(!ata_read(0, 1, buf));
}

static void test_identify_waits_for_a_busy_drive(void)
{
    reset_fake(DISK_SECTORS);
    dev.busy_reads = SPIN_UP_READS;  // still spinning up after power on
    CHECK(ata_init() == DISK_SECTORS);
    CHECK(dev.ignored_writes == 0);
}

static void test_reads_return_the_disk_contents(void)
{
    uint8_t buf[3 * SECTOR];

    attach_disk(DISK_SECTORS);
    CHECK(ata_read(5, 3, buf));
    CHECK(sectors_match(buf, 5, 3));
    CHECK(ata_read(DISK_SECTORS - 1, 1, buf));
    CHECK(sectors_match(buf, DISK_SECTORS - 1, 1));
    CHECK(dev.protocol_errors == 0);
}

static void test_large_reads_are_split_into_255_sector_commands(void)
{
    static uint8_t buf[600 * SECTOR];

    attach_disk(DISK_SECTORS);
    CHECK(ata_read(7, 600, buf));
    CHECK(sectors_match(buf, 7, 600));
    CHECK(dev.reads_issued == 3);
    CHECK(dev.read_batch[0] == 255 && dev.read_batch[1] == 255 && dev.read_batch[2] == 90);
    CHECK(dev.protocol_errors == 0);
}

static void test_reads_off_the_disk_are_refused(void)
{
    uint8_t buf[2 * SECTOR];

    attach_disk(DISK_SECTORS);
    CHECK(!ata_read(DISK_SECTORS, 1, buf));
    CHECK(!ata_read(DISK_SECTORS - 1, 2, buf));
    CHECK(!ata_read(10, UINT32_MAX, buf));  // lba + count would wrap
    CHECK(dev.reads_issued == 0);
    CHECK(printk_calls == 3);
}

static void test_a_read_error_is_reported_and_the_drive_reset(void)
{
    uint8_t buf[4 * SECTOR];

    attach_disk(DISK_SECTORS);
    dev.fail_lba = 7;
    CHECK(!ata_read(5, 4, buf));
    CHECK(printk_calls == 1);
    CHECK(dev.error_seen == ERR_UNC);  // read before the reset clears it
    CHECK(dev.resets == 1);

    // The drive is usable again.
    dev.fail_lba = NO_FAILURE;
    CHECK(ata_read(5, 4, buf));
    CHECK(sectors_match(buf, 5, 4));
}

static void test_a_drive_that_hangs_mid_read_times_out_and_is_reset(void)
{
    uint8_t buf[SECTOR];

    attach_disk(DISK_SECTORS);
    dev.hang_on_read = true;
    CHECK(!ata_read(3, 1, buf));
    CHECK(printk_calls == 1);
    CHECK(dev.resets == 1);

    dev.hang_on_read = false;
    CHECK(ata_read(3, 1, buf));
    CHECK(sectors_match(buf, 3, 1));
}

static void test_a_busy_drive_is_reset_before_a_command(void)
{
    uint8_t buf[SECTOR];

    attach_disk(DISK_SECTORS);
    dev.hung = true;
    CHECK(ata_read(3, 1, buf));
    CHECK(sectors_match(buf, 3, 1));
    CHECK(dev.resets == 1);
    CHECK(printk_calls == 1);  // the reset is logged, not silent
}

static void test_a_drive_left_with_data_pending_is_reset_first(void)
{
    uint8_t buf[SECTOR];

    attach_disk(DISK_SECTORS);
    // Someone started a read and never collected the data.
    dev.next_lba = 100;
    dev.left = 1;
    dev.status = ST_DRDY | ST_DRQ;
    CHECK(ata_read(9, 1, buf));
    CHECK(sectors_match(buf, 9, 1));
    CHECK(dev.resets == 1);
    CHECK(printk_calls == 1);
}

static void test_a_dead_drive_fails_reads(void)
{
    uint8_t buf[SECTOR];

    attach_disk(DISK_SECTORS);
    dev.dead = true;
    CHECK(!ata_read(3, 1, buf));
    CHECK(dev.resets == 1);
    CHECK(dev.reads_issued == 0);  // nothing is sent to a drive that never recovers
    CHECK(printk_calls == 2);      // not ready, then did not recover
}

// ---- writing --------------------------------------------------------------

// Bytes that differ from what the fake disk starts with.
static void fill_pattern(uint8_t *buf, size_t len, uint8_t seed)
{
    for (size_t i = 0; i < len; i++) {
        buf[i] = (uint8_t)(seed + i * 13);
    }
}

static void test_writes_reach_the_medium(void)
{
    uint8_t buf[3 * SECTOR];
    uint8_t before[SECTOR], after[SECTOR];

    attach_disk(DISK_SECTORS);
    memcpy(before, disk_bytes + 19 * SECTOR, SECTOR);
    memcpy(after, disk_bytes + 23 * SECTOR, SECTOR);
    fill_pattern(buf, sizeof(buf), 1);

    CHECK(ata_write(20, 3, buf));
    CHECK(sectors_match(buf, 20, 3));
    CHECK(memcmp(before, disk_bytes + 19 * SECTOR, SECTOR) == 0);  // neighbours untouched
    CHECK(memcmp(after, disk_bytes + 23 * SECTOR, SECTOR) == 0);
    CHECK(dev.writes_issued == 1 && dev.write_batch[0] == 3);
    CHECK(dev.flushes == 1);
    CHECK(dev.cached_sectors == 0);  // flushed, not only in the drive's cache
    CHECK(dev.ignored_writes == 0);  // no command sent while the drive was busy
    CHECK(dev.protocol_errors == 0);
    CHECK(printk_calls == 0);
}

static void test_written_sectors_read_back(void)
{
    uint8_t out[2 * SECTOR], in[2 * SECTOR];

    attach_disk(DISK_SECTORS);
    fill_pattern(out, sizeof(out), 2);
    CHECK(ata_write(DISK_SECTORS - 2, 2, out));  // the last two sectors
    CHECK(ata_read(DISK_SECTORS - 2, 2, in));
    CHECK(memcmp(in, out, sizeof(in)) == 0);
    CHECK(dev.protocol_errors == 0);
}

static void test_large_writes_are_split_and_flushed_once(void)
{
    static uint8_t buf[600 * SECTOR];

    attach_disk(DISK_SECTORS);
    fill_pattern(buf, sizeof(buf), 3);
    CHECK(ata_write(11, 600, buf));
    CHECK(sectors_match(buf, 11, 600));
    CHECK(dev.writes_issued == 3);
    CHECK(dev.write_batch[0] == 255 && dev.write_batch[1] == 255 && dev.write_batch[2] == 90);
    CHECK(dev.flushes == 1);
    CHECK(dev.cached_sectors == 0);
    CHECK(dev.ignored_writes == 0);
    CHECK(dev.protocol_errors == 0);
}

static void test_writes_off_the_disk_are_refused(void)
{
    uint8_t buf[2 * SECTOR];

    attach_disk(DISK_SECTORS);
    fill_pattern(buf, sizeof(buf), 4);
    CHECK(!ata_write(DISK_SECTORS, 1, buf));
    CHECK(!ata_write(DISK_SECTORS - 1, 2, buf));
    CHECK(!ata_write(10, UINT32_MAX, buf));  // lba + count would wrap
    CHECK(dev.writes_issued == 0);
    CHECK(dev.flushes == 0);
    CHECK(printk_calls == 3);
}

static void test_writes_fail_without_a_drive(void)
{
    uint8_t buf[SECTOR];

    reset_fake(DISK_SECTORS);
    dev.present = false;
    CHECK(ata_init() == 0);
    fill_pattern(buf, sizeof(buf), 5);
    CHECK(!ata_write(0, 1, buf));
}

static void test_a_write_error_is_reported_and_the_drive_reset(void)
{
    uint8_t buf[4 * SECTOR];

    attach_disk(DISK_SECTORS);
    fill_pattern(buf, sizeof(buf), 6);
    dev.fail_lba = 32;
    CHECK(!ata_write(30, 4, buf));
    CHECK(printk_calls == 1);
    CHECK(dev.error_seen == ERR_UNC);  // read before the reset clears it
    CHECK(dev.resets == 1);
    CHECK(dev.flushes == 0);           // a failed write is not reported as done

    // The drive is usable again.
    dev.fail_lba = NO_FAILURE;
    CHECK(ata_write(30, 4, buf));
    CHECK(sectors_match(buf, 30, 4));
}

static void test_an_error_on_the_last_sector_fails_the_write(void)
{
    uint8_t buf[2 * SECTOR];

    attach_disk(DISK_SECTORS);
    fill_pattern(buf, sizeof(buf), 7);
    dev.fail_lba = 41;  // shows up only after the final sector's data
    CHECK(!ata_write(40, 2, buf));
    CHECK(printk_calls == 1);
    CHECK(dev.resets == 1);
    CHECK(dev.flushes == 0);
}

static void test_a_drive_that_hangs_mid_write_times_out_and_is_reset(void)
{
    uint8_t buf[SECTOR];

    attach_disk(DISK_SECTORS);
    fill_pattern(buf, sizeof(buf), 8);
    dev.hang_on_write = true;
    CHECK(!ata_write(3, 1, buf));
    CHECK(printk_calls == 1);
    CHECK(dev.resets == 1);

    dev.hang_on_write = false;
    CHECK(ata_write(3, 1, buf));
    CHECK(sectors_match(buf, 3, 1));
}

static void test_a_failed_flush_fails_the_write(void)
{
    uint8_t buf[SECTOR];

    attach_disk(DISK_SECTORS);
    fill_pattern(buf, sizeof(buf), 9);
    dev.fail_flush = true;
    CHECK(!ata_write(50, 1, buf));
    CHECK(dev.flushes == 1);
    CHECK(printk_calls == 1);
    CHECK(dev.error_seen == ERR_ABRT);
    CHECK(dev.resets == 1);
}

int main(void)
{
    for (size_t i = 0; i < sizeof(disk_bytes); i++) {
        disk_bytes[i] = (uint8_t)(i * 7 + i / SECTOR);
    }

    test_identify_reports_the_disk_size();
    test_identify_caps_the_size_at_lba28();
    test_no_drive_is_reported_as_zero();
    test_packet_devices_are_not_disks();
    test_identify_waits_for_a_busy_drive();
    test_reads_return_the_disk_contents();
    test_large_reads_are_split_into_255_sector_commands();
    test_reads_off_the_disk_are_refused();
    test_a_read_error_is_reported_and_the_drive_reset();
    test_a_drive_that_hangs_mid_read_times_out_and_is_reset();
    test_a_busy_drive_is_reset_before_a_command();
    test_a_drive_left_with_data_pending_is_reset_first();
    test_a_dead_drive_fails_reads();
    test_writes_reach_the_medium();
    test_written_sectors_read_back();
    test_large_writes_are_split_and_flushed_once();
    test_writes_off_the_disk_are_refused();
    test_writes_fail_without_a_drive();
    test_a_write_error_is_reported_and_the_drive_reset();
    test_an_error_on_the_last_sector_fails_the_write();
    test_a_drive_that_hangs_mid_write_times_out_and_is_reset();
    test_a_failed_flush_fails_the_write();

    printf("test_ata: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
