// Host unit tests for ata.c against a simulated primary-bus ATA drive.
//
// The fake drive implements the port I/O functions ata.c calls (io.h) and
// models the parts of the ATA protocol the driver relies on: BSY/DRQ/ERR
// status, register writes ignored while the drive is busy, IDENTIFY, READ
// SECTORS (count 0 = 256), software reset, and injected faults.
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
    uint32_t fail_lba;      // reading this sector fails with ERR
    uint32_t busy_reads;    // status reads left before BSY clears
    bool hung;              // BSY until a software reset
    bool hang_on_read;      // a READ command hangs the drive
    bool dead;              // BSY forever, even after a reset
    // Registers and transfer state.
    uint8_t drive, count, lba_low, lba_mid, lba_high, control;
    uint8_t status, error;
    bool identify_ready;
    uint32_t next_lba, left;
    // Observations.
    uint32_t reads_issued;
    uint32_t batch[MAX_COMMANDS];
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

// Status after a sector was transferred (or a command started).
static void next_sector_status(void)
{
    if (dev.left == 0) {
        dev.status = ST_DRDY;
    } else if (dev.next_lba == dev.fail_lba) {
        dev.status = ST_DRDY | ST_ERR;
        dev.error = ERR_UNC;
        dev.left = 0;
    } else {
        dev.status = ST_DRDY | ST_DRQ;
    }
}

static void start_read(void)
{
    uint32_t count = dev.count == 0 ? 256 : dev.count;

    if (dev.reads_issued < MAX_COMMANDS) {
        dev.batch[dev.reads_issued] = count;
    }
    dev.reads_issued++;
    dev.next_lba = ((uint32_t)(dev.drive & 0x0F) << 24) | ((uint32_t)dev.lba_high << 16) |
                   ((uint32_t)dev.lba_mid << 8) | dev.lba_low;
    dev.left = count;
    dev.error = 0;
    if (dev.hang_on_read) {
        dev.hung = true;
        return;
    }
    if ((dev.drive & DRIVE_LBA_MASTER) != DRIVE_LBA_MASTER ||
        (uint64_t)dev.next_lba + count > DISK_SECTORS) {
        dev.status = ST_DRDY | ST_ERR;
        dev.error = ERR_ABRT;
        dev.left = 0;
        return;
    }
    next_sector_status();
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
    dev.status = ST_DRDY | ST_DRQ;
}

static void software_reset(void)
{
    dev.resets++;
    dev.hung = false;
    dev.busy_reads = 0;
    dev.identify_ready = false;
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
        if (value == CMD_READ) {
            start_read();
        } else if (value == CMD_IDENTIFY) {
            start_identify();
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
        !(dev.status & ST_DRQ)) {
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
    CHECK(dev.batch[0] == 255 && dev.batch[1] == 255 && dev.batch[2] == 90);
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

    printf("test_ata: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
