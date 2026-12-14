// Host unit tests for acpi.c: finding how to power off in the firmware's ACPI
// tables, and the port writes that do it.
//
// The tests lay the tables out in a fake physical memory. Every map() call
// gets its own heap copy of exactly the bytes it asked for, so
// AddressSanitizer reports any read past what acpi.c mapped. The PM1 control
// ports are faked too.
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../acpi.h"
#include "../io.h"

// Where the firmware leaves things, as the tests lay them out.
#define PHYS_SIZE 0x110000
#define BDA_EBDA_SEGMENT 0x40E
#define EBDA_SEGMENT 0x9FC0
#define EBDA_ADDR 0x9FC00
#define EBDA_SEARCH_SIZE 1024
#define BIOS_AREA_START 0xE0000
#define BIOS_AREA_END 0x100000
#define RSDP_ADDR 0xF5A10
#define RSDT_ADDR 0x100000
#define APIC_ADDR 0x100080
#define FADT_ADDR 0x100100
#define DSDT_ADDR 0x101000
#define UNMAPPED_ADDR PHYS_SIZE

// Table layouts, as the ACPI spec defines them.
#define RSDP_SIZE 20
#define RSDP_CHECKSUM 8
#define RSDP_REVISION 15
#define RSDP_RSDT 16
#define HEADER_SIZE 36
#define HEADER_LENGTH 4
#define HEADER_CHECKSUM 9
#define FADT_SIZE 116
#define FADT_MIN_SIZE 72
#define FADT_DSDT 40
#define FADT_PM1A_CNT 64
#define FADT_PM1B_CNT 68

// The PM1 control register.
#define SCI_EN 0x0001
#define SLP_TYP_SHIFT 10
#define SLP_TYP_BITS (7u << SLP_TYP_SHIFT)
#define SLP_EN 0x2000

#define QEMU_PM1A 0x604
#define BOCHS_PM1A 0xB004
#define PM1B 0x608
#define MAX_MAPS 64
#define MAX_PORT_WRITES 8

static int checks;
static int failures;

#define CHECK(cond) do {                                                \
    checks++;                                                           \
    if (!(cond)) {                                                      \
        failures++;                                                     \
        fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                                   \
} while (0)

// ---- fake physical memory -------------------------------------------------

static uint8_t phys[PHYS_SIZE];
static void *maps[MAX_MAPS];
static int map_count;

static const void *fake_map(uint64_t pa, uint64_t size)
{
    if (size == 0 || pa > PHYS_SIZE || size > PHYS_SIZE - pa) {
        return NULL;
    }
    if (map_count == MAX_MAPS) {
        fprintf(stderr, "test_acpi: more than %d maps\n", MAX_MAPS);
        exit(1);
    }
    void *copy = malloc(size);
    if (copy == NULL) {
        fprintf(stderr, "test_acpi: out of memory\n");
        exit(1);
    }
    memcpy(copy, phys + pa, size);
    maps[map_count++] = copy;
    return copy;
}

static void free_maps(void)
{
    for (int i = 0; i < map_count; i++) {
        free(maps[i]);
    }
    map_count = 0;
}

static void put16(uint64_t pa, uint16_t value)
{
    phys[pa] = (uint8_t)value;
    phys[pa + 1] = (uint8_t)(value >> 8);
}

static void put32(uint64_t pa, uint32_t value)
{
    put16(pa, (uint16_t)value);
    put16(pa + 2, (uint16_t)(value >> 16));
}

// Set the byte at checksum so the size bytes at pa sum to zero.
static void seal(uint64_t pa, uint32_t size, uint32_t checksum)
{
    uint8_t sum = 0;

    phys[pa + checksum] = 0;
    for (uint32_t i = 0; i < size; i++) {
        sum = (uint8_t)(sum + phys[pa + i]);
    }
    phys[pa + checksum] = (uint8_t)-sum;
}

static uint32_t table_length(uint64_t pa)
{
    return (uint32_t)phys[pa + HEADER_LENGTH] | (uint32_t)phys[pa + HEADER_LENGTH + 1] << 8 |
           (uint32_t)phys[pa + HEADER_LENGTH + 2] << 16 | (uint32_t)phys[pa + HEADER_LENGTH + 3] << 24;
}

static void seal_table(uint64_t pa)
{
    seal(pa, table_length(pa), HEADER_CHECKSUM);
}

static void write_rsdp(uint64_t pa, uint32_t rsdt)
{
    memcpy(phys + pa, "RSD PTR ", 8);
    memcpy(phys + pa + 9, "JOSTST", 6);  // OEM ID
    phys[pa + RSDP_REVISION] = 0;        // ACPI 1.0
    put32(pa + RSDP_RSDT, rsdt);
    seal(pa, RSDP_SIZE, RSDP_CHECKSUM);
}

static void write_header(uint64_t pa, const char *signature, uint32_t length)
{
    memcpy(phys + pa, signature, 4);
    put32(pa + HEADER_LENGTH, length);
    phys[pa + 8] = 1;                   // revision
    memcpy(phys + pa + 10, "JOSTST", 6);
}

static void write_rsdt(uint64_t pa, const uint32_t *entries, uint32_t count)
{
    write_header(pa, "RSDT", HEADER_SIZE + 4 * count);
    for (uint32_t i = 0; i < count; i++) {
        put32(pa + HEADER_SIZE + 4 * i, entries[i]);
    }
    seal_table(pa);
}

static void write_fadt(uint64_t pa, uint32_t dsdt, uint32_t pm1a, uint32_t pm1b)
{
    write_header(pa, "FACP", FADT_SIZE);
    put32(pa + FADT_DSDT, dsdt);
    put32(pa + FADT_PM1A_CNT, pm1a);
    put32(pa + FADT_PM1B_CNT, pm1b);
    seal_table(pa);
}

static void write_dsdt(uint64_t pa, const uint8_t *aml, uint32_t size)
{
    write_header(pa, "DSDT", HEADER_SIZE + size);
    memcpy(phys + pa + HEADER_SIZE, aml, size);
    seal_table(pa);
}

// Name (_S5, Package (0x04) { Zero, Zero, Zero, Zero }), as QEMU writes it,
// after a little of the AML that comes before it.
static const uint8_t qemu_aml[] = {
    0x10, 0x05, 0x5C, 0x00,                          // Scope (\) {...}
    0x08, '_', 'S', '5', '_', 0x12, 0x06, 0x04, 0x00, 0x00, 0x00, 0x00,
    0x5B, 0x80, 'P', 'C', 'S', 'T', 0x01,            // OperationRegion follows
};

// A QEMU-like machine: the RSDP in the BIOS area, an RSDT listing an APIC
// table and then the FADT, and a DSDT with QEMU's _S5.
static void make_machine(void)
{
    static const uint32_t entries[] = {APIC_ADDR, FADT_ADDR};

    free_maps();
    memset(phys, 0, sizeof(phys));
    write_rsdp(RSDP_ADDR, RSDT_ADDR);
    write_rsdt(RSDT_ADDR, entries, 2);
    write_header(APIC_ADDR, "APIC", HEADER_SIZE + 8);
    seal_table(APIC_ADDR);
    write_fadt(FADT_ADDR, DSDT_ADDR, QEMU_PM1A, 0);
    write_dsdt(DSDT_ADDR, qemu_aml, sizeof(qemu_aml));
}

static void make_machine_with_aml(const uint8_t *aml, uint32_t size)
{
    make_machine();
    write_dsdt(DSDT_ADDR, aml, size);
}

static enum acpi_result_t find(struct acpi_s5_t *s5)
{
    memset(s5, 0xEE, sizeof(*s5));
    return acpi_find_s5(fake_map, s5);
}

// ---- fake ports ------------------------------------------------------------

struct port_write_t {
    uint16_t port;
    uint16_t value;
};

static uint16_t pm1a_value;
static uint16_t pm1b_value;
static struct port_write_t port_writes[MAX_PORT_WRITES];
static int port_write_count;
static int stray_port_accesses;

static uint16_t *fake_port(uint16_t port)
{
    if (port == QEMU_PM1A) {
        return &pm1a_value;
    }
    if (port == PM1B) {
        return &pm1b_value;
    }
    stray_port_accesses++;
    return NULL;
}

uint16_t in_word(uint16_t port)
{
    uint16_t *reg = fake_port(port);
    return reg == NULL ? 0xFFFF : *reg;
}

void out_word(uint16_t port, uint16_t value)
{
    uint16_t *reg = fake_port(port);

    if (port_write_count < MAX_PORT_WRITES) {
        port_writes[port_write_count] = (struct port_write_t){port, value};
    }
    port_write_count++;
    if (reg != NULL) {
        *reg = value;
    }
}

static void reset_ports(uint16_t pm1a, uint16_t pm1b)
{
    pm1a_value = pm1a;
    pm1b_value = pm1b;
    port_write_count = 0;
    stray_port_accesses = 0;
}

// ---- finding the tables ----------------------------------------------------

static void test_finds_qemus_s5(void)
{
    struct acpi_s5_t s5;

    make_machine();
    CHECK(find(&s5) == ACPI_OK);
    CHECK(s5.pm1a_cnt == QEMU_PM1A);
    CHECK(s5.pm1b_cnt == 0);
    CHECK(s5.slp_typa == 0);
    CHECK(s5.slp_typb == 0);
}

static void test_finds_the_rsdp_in_the_ebda(void)
{
    struct acpi_s5_t s5;
    uint64_t rsdp = EBDA_ADDR + EBDA_SEARCH_SIZE - 32;  // the last slot it fits in

    make_machine();
    memset(phys + RSDP_ADDR, 0, RSDP_SIZE);
    put16(BDA_EBDA_SEGMENT, EBDA_SEGMENT);
    write_rsdp(rsdp, RSDT_ADDR);
    CHECK(find(&s5) == ACPI_OK);
    CHECK(s5.pm1a_cnt == QEMU_PM1A);
}

static void test_searches_the_bios_area_to_its_end(void)
{
    struct acpi_s5_t s5;

    make_machine();
    memset(phys + RSDP_ADDR, 0, RSDP_SIZE);
    write_rsdp(BIOS_AREA_END - 32, RSDT_ADDR);
    put16(BDA_EBDA_SEGMENT, EBDA_SEGMENT);  // an EBDA without an RSDP
    CHECK(find(&s5) == ACPI_OK);

    make_machine();
    memset(phys + RSDP_ADDR, 0, RSDP_SIZE);
    write_rsdp(BIOS_AREA_START, RSDT_ADDR);
    CHECK(find(&s5) == ACPI_OK);
}

static void test_rejects_rsdps_that_are_not_valid(void)
{
    struct acpi_s5_t s5;

    make_machine();
    phys[RSDP_ADDR + RSDP_CHECKSUM]++;
    CHECK(find(&s5) == ACPI_NO_RSDP);

    make_machine();
    memset(phys + RSDP_ADDR, 0, RSDP_SIZE);
    write_rsdp(RSDP_ADDR + 8, RSDT_ADDR);  // not on a 16-byte boundary
    CHECK(find(&s5) == ACPI_NO_RSDP);

    make_machine();
    memset(phys + RSDP_ADDR, 0, RSDP_SIZE);
    write_rsdp(EBDA_ADDR + EBDA_SEARCH_SIZE, RSDT_ADDR);  // past the EBDA's first KiB
    put16(BDA_EBDA_SEGMENT, EBDA_SEGMENT);
    CHECK(find(&s5) == ACPI_NO_RSDP);

    make_machine();
    memset(phys + RSDP_ADDR, 0, RSDP_SIZE);
    CHECK(find(&s5) == ACPI_NO_RSDP);
}

static void test_skips_a_false_rsdp_signature(void)
{
    struct acpi_s5_t s5;

    make_machine();
    memcpy(phys + RSDP_ADDR - 16, "RSD PTR ", 8);  // no valid checksum
    CHECK(find(&s5) == ACPI_OK);

    // In the last 16 bytes of each area there is no room for an RSDP: a
    // signature there must not be read past the area.
    make_machine();
    put16(BDA_EBDA_SEGMENT, EBDA_SEGMENT);
    memcpy(phys + EBDA_ADDR + EBDA_SEARCH_SIZE - 16, "RSD PTR ", 8);
    memcpy(phys + BIOS_AREA_END - 16, "RSD PTR ", 8);
    CHECK(find(&s5) == ACPI_OK);
}

static void test_rejects_a_bad_rsdt(void)
{
    struct acpi_s5_t s5;

    make_machine();
    phys[RSDT_ADDR + HEADER_SIZE]++;
    CHECK(find(&s5) == ACPI_BAD_RSDT);

    make_machine();
    memcpy(phys + RSDT_ADDR, "XSDT", 4);
    seal_table(RSDT_ADDR);
    CHECK(find(&s5) == ACPI_BAD_RSDT);

    make_machine();
    put32(RSDT_ADDR + HEADER_LENGTH, HEADER_SIZE - 1);
    seal_table(RSDT_ADDR);
    CHECK(find(&s5) == ACPI_BAD_RSDT);

    make_machine();
    write_rsdp(RSDP_ADDR, UNMAPPED_ADDR);
    CHECK(find(&s5) == ACPI_BAD_RSDT);

    make_machine();
    put32(RSDT_ADDR + HEADER_LENGTH, PHYS_SIZE);  // runs off the end of memory
    CHECK(find(&s5) == ACPI_BAD_RSDT);
}

static void test_finds_the_fadt_among_other_tables(void)
{
    struct acpi_s5_t s5;
    const uint32_t entries[] = {UNMAPPED_ADDR, 0, APIC_ADDR, FADT_ADDR + 4, FADT_ADDR};

    make_machine();
    write_rsdt(RSDT_ADDR, entries, 5);
    CHECK(find(&s5) == ACPI_OK);

    // A length that is not a whole number of entries: the part entry is ignored.
    make_machine();
    put32(RSDT_ADDR + HEADER_LENGTH, HEADER_SIZE + 2 * 4 + 3);
    seal_table(RSDT_ADDR);
    CHECK(find(&s5) == ACPI_OK);
}

static void test_reports_a_missing_fadt(void)
{
    struct acpi_s5_t s5;
    const uint32_t only_apic[] = {APIC_ADDR};

    make_machine();
    write_rsdt(RSDT_ADDR, only_apic, 1);
    CHECK(find(&s5) == ACPI_NO_FADT);

    make_machine();
    write_rsdt(RSDT_ADDR, NULL, 0);
    CHECK(find(&s5) == ACPI_NO_FADT);

    make_machine();
    phys[FADT_ADDR + FADT_PM1A_CNT]++;  // checksum now wrong
    CHECK(find(&s5) == ACPI_NO_FADT);
}

static void test_rejects_a_fadt_without_pm1_ports(void)
{
    struct acpi_s5_t s5;

    make_machine();
    put32(FADT_ADDR + HEADER_LENGTH, FADT_MIN_SIZE - 1);
    seal_table(FADT_ADDR);
    CHECK(find(&s5) == ACPI_BAD_FADT);

    make_machine();
    write_fadt(FADT_ADDR, DSDT_ADDR, 0, 0);
    CHECK(find(&s5) == ACPI_BAD_FADT);

    make_machine();
    write_fadt(FADT_ADDR, DSDT_ADDR, 0x10000, 0);
    CHECK(find(&s5) == ACPI_BAD_FADT);

    make_machine();
    write_fadt(FADT_ADDR, DSDT_ADDR, QEMU_PM1A, 0x10000);
    CHECK(find(&s5) == ACPI_BAD_FADT);
}

static void test_accepts_the_shortest_fadt(void)
{
    struct acpi_s5_t s5;

    make_machine();
    put32(FADT_ADDR + HEADER_LENGTH, FADT_MIN_SIZE);
    seal_table(FADT_ADDR);
    CHECK(find(&s5) == ACPI_OK);
}

static void test_reads_a_pm1b_port(void)
{
    struct acpi_s5_t s5;
    static const uint8_t aml[] = {
        0x08, '_', 'S', '5', '_', 0x12, 0x08, 0x04, 0x0A, 0x05, 0x0A, 0x06, 0x00, 0x00,
    };

    make_machine_with_aml(aml, sizeof(aml));
    write_fadt(FADT_ADDR, DSDT_ADDR, BOCHS_PM1A, PM1B);
    CHECK(find(&s5) == ACPI_OK);
    CHECK(s5.pm1a_cnt == BOCHS_PM1A);
    CHECK(s5.pm1b_cnt == PM1B);
    CHECK(s5.slp_typa == 5);
    CHECK(s5.slp_typb == 6);
}

static void test_rejects_a_bad_dsdt(void)
{
    struct acpi_s5_t s5;

    make_machine();
    phys[DSDT_ADDR + HEADER_SIZE]++;
    CHECK(find(&s5) == ACPI_BAD_DSDT);

    make_machine();
    memcpy(phys + DSDT_ADDR, "SSDT", 4);
    seal_table(DSDT_ADDR);
    CHECK(find(&s5) == ACPI_BAD_DSDT);

    make_machine();
    write_fadt(FADT_ADDR, UNMAPPED_ADDR, QEMU_PM1A, 0);
    CHECK(find(&s5) == ACPI_BAD_DSDT);

    make_machine();
    write_fadt(FADT_ADDR, 0, QEMU_PM1A, 0);
    CHECK(find(&s5) == ACPI_BAD_DSDT);
}

// ---- finding _S5_ in the AML ------------------------------------------------

static void test_reads_a_root_prefixed_s5(void)
{
    struct acpi_s5_t s5;
    // Name (\_S5, Package (0x02) { One, 0x07 }): a name from the root, as
    // Bochs writes _S5.
    static const uint8_t aml[] = {
        0x08, '\\', '_', 'S', '5', '_', 0x12, 0x05, 0x02, 0x01, 0x0A, 0x07,
    };

    make_machine_with_aml(aml, sizeof(aml));
    CHECK(find(&s5) == ACPI_OK);
    CHECK(s5.slp_typa == 1);
    CHECK(s5.slp_typb == 7);
}

static void test_skips_s5_that_is_not_a_name(void)
{
    struct acpi_s5_t s5;
    // A method call to _S5_ before the real Name: only the Name counts.
    static const uint8_t aml[] = {
        0x14, 0x0A, 'T', 'E', 'S', 'T', 0x00, '_', 'S', '5', '_',
        0x08, '_', 'S', '5', '_', 0x12, 0x06, 0x02, 0x0A, 0x03, 0x0A, 0x04,
    };

    make_machine_with_aml(aml, sizeof(aml));
    CHECK(find(&s5) == ACPI_OK);
    CHECK(s5.slp_typa == 3);
    CHECK(s5.slp_typb == 4);
}

static void test_reads_a_long_package_length(void)
{
    struct acpi_s5_t s5;
    // PkgLength in two bytes: the lead byte's top two bits say one more follows.
    static const uint8_t aml[] = {
        0x08, '_', 'S', '5', '_', 0x12, 0x46, 0x00, 0x02, 0x0A, 0x02, 0x00,
    };

    make_machine_with_aml(aml, sizeof(aml));
    CHECK(find(&s5) == ACPI_OK);
    CHECK(s5.slp_typa == 2);
    CHECK(s5.slp_typb == 0);
}

static void test_reports_a_missing_s5(void)
{
    struct acpi_s5_t s5;
    static const uint8_t no_s5[] = {0x08, '_', 'S', '4', '_', 0x12, 0x06, 0x02, 0x00, 0x00};
    // Name (_S5, 0x05), then bytes that would pass for a package's count and
    // elements.
    static const uint8_t not_a_package[] = {0x08, '_', 'S', '5', '_', 0x0A, 0x05, 0x02, 0x00, 0x00};
    // A Zero after it, which must not be read as a second element.
    static const uint8_t one_element[] = {0x08, '_', 'S', '5', '_', 0x12, 0x03, 0x01, 0x00, 0x00};
    static const uint8_t word_value[] = {
        0x08, '_', 'S', '5', '_', 0x12, 0x07, 0x02, 0x0B, 0x05, 0x00, 0x00,
    };
    static const uint8_t too_big[] = {0x08, '_', 'S', '5', '_', 0x12, 0x05, 0x02, 0x0A, 0x08, 0x00};
    static const uint8_t no_name_op[] = {0x00, '_', 'S', '5', '_', 0x12, 0x04, 0x02, 0x00, 0x00};

    make_machine_with_aml(no_s5, sizeof(no_s5));
    CHECK(find(&s5) == ACPI_NO_S5);
    make_machine_with_aml(not_a_package, sizeof(not_a_package));
    CHECK(find(&s5) == ACPI_NO_S5);
    make_machine_with_aml(one_element, sizeof(one_element));
    CHECK(find(&s5) == ACPI_NO_S5);
    make_machine_with_aml(word_value, sizeof(word_value));
    CHECK(find(&s5) == ACPI_NO_S5);
    make_machine_with_aml(too_big, sizeof(too_big));
    CHECK(find(&s5) == ACPI_NO_S5);
    make_machine_with_aml(no_name_op, sizeof(no_name_op));
    CHECK(find(&s5) == ACPI_NO_S5);
}

// Every prefix of a good _S5_ is cut off by the end of the table: none may
// be read past it (AddressSanitizer would report the read).
static void test_never_reads_past_the_dsdt(void)
{
    struct acpi_s5_t s5;
    static const uint8_t aml[] = {
        0x08, '\\', '_', 'S', '5', '_', 0x12, 0x47, 0x00, 0x02, 0x0A, 0x05, 0x0A, 0x05,
    };

    for (uint32_t size = 0; size < sizeof(aml); size++) {
        make_machine_with_aml(aml, size);
        CHECK(find(&s5) == ACPI_NO_S5);
    }
    make_machine_with_aml(aml, sizeof(aml));
    CHECK(find(&s5) == ACPI_OK);
}

static void test_leaves_the_result_alone_on_failure(void)
{
    struct acpi_s5_t s5;

    make_machine();
    write_fadt(FADT_ADDR, DSDT_ADDR, 0, 0);
    CHECK(find(&s5) == ACPI_BAD_FADT);
    CHECK(s5.pm1a_cnt == 0xEEEE);
    CHECK(s5.slp_typa == 0xEE);
}

// ---- powering off ---------------------------------------------------------

static void test_enter_s5_writes_the_sleep_type_and_enable(void)
{
    const struct acpi_s5_t s5 = {.pm1a_cnt = QEMU_PM1A, .pm1b_cnt = 0, .slp_typa = 5, .slp_typb = 0};

    reset_ports(SCI_EN | SLP_TYP_BITS, 0);
    acpi_enter_s5(&s5);
    CHECK(port_write_count == 1);
    CHECK(port_writes[0].port == QEMU_PM1A);
    // SCI_EN is kept, the old sleep type replaced.
    CHECK(port_writes[0].value == (SCI_EN | 5 << SLP_TYP_SHIFT | SLP_EN));
    CHECK(stray_port_accesses == 0);
}

static void test_enter_s5_writes_pm1b_after_pm1a(void)
{
    const struct acpi_s5_t s5 = {.pm1a_cnt = QEMU_PM1A, .pm1b_cnt = PM1B, .slp_typa = 0, .slp_typb = 7};

    reset_ports(SCI_EN, 0);
    acpi_enter_s5(&s5);
    CHECK(port_write_count == 2);
    CHECK(port_writes[0].port == QEMU_PM1A);
    CHECK(port_writes[0].value == (SCI_EN | SLP_EN));
    CHECK(port_writes[1].port == PM1B);
    CHECK(port_writes[1].value == (7 << SLP_TYP_SHIFT | SLP_EN));
    CHECK(stray_port_accesses == 0);
}

int main(void)
{
    test_finds_qemus_s5();
    test_finds_the_rsdp_in_the_ebda();
    test_searches_the_bios_area_to_its_end();
    test_rejects_rsdps_that_are_not_valid();
    test_skips_a_false_rsdp_signature();
    test_rejects_a_bad_rsdt();
    test_finds_the_fadt_among_other_tables();
    test_reports_a_missing_fadt();
    test_rejects_a_fadt_without_pm1_ports();
    test_accepts_the_shortest_fadt();
    test_reads_a_pm1b_port();
    test_rejects_a_bad_dsdt();
    test_reads_a_root_prefixed_s5();
    test_skips_s5_that_is_not_a_name();
    test_reads_a_long_package_length();
    test_reports_a_missing_s5();
    test_never_reads_past_the_dsdt();
    test_leaves_the_result_alone_on_failure();
    test_enter_s5_writes_the_sleep_type_and_enable();
    test_enter_s5_writes_pm1b_after_pm1a();
    free_maps();

    printf("test_acpi: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
