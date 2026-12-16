/// @file
/// acpi.c - find how to power off in the firmware's ACPI tables, and do it.
///
/// The path through the tables (ACPI 1.0, which every BIOS provides):
///   RSDP  found by its signature in the EBDA or the BIOS area
///   RSDT  the root table, listing the others by physical address
///   FADT  signature "FACP": the PM1 control ports and where the DSDT is
///   DSDT  AML bytecode holding Name (_S5_, Package () { SLP_TYPa, SLP_TYPb })
/// Writing SLP_TYP with SLP_EN to the PM1 control ports then powers off.
///
/// Everything read comes from the firmware, so every table is checked
/// (signature, length, checksum) and no read goes past what was mapped.
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "acpi.h"
#include "io.h"

// Where the RSDP may be: the first KiB of the EBDA, whose segment the BIOS
// data area holds, then the BIOS area below 1 MiB. Always on 16 bytes.
#define BDA_EBDA_SEGMENT 0x40E
#define EBDA_SEARCH_SIZE 1024
#define BIOS_AREA_START 0xE0000
#define BIOS_AREA_SIZE 0x20000
#define RSDP_ALIGN 16

#define RSDP_SIGNATURE "RSD PTR "
#define RSDP_SIGNATURE_SIZE 8
#define RSDP_SIZE 20  // the ACPI 1.0 part, which its checksum covers
#define RSDP_RSDT 16

// Every table but the RSDP starts with this header.
#define SIGNATURE_SIZE 4
#define HEADER_SIZE 36
#define HEADER_LENGTH 4
#define RSDT_ENTRY_SIZE 4

#define FADT_MIN_SIZE 72  // enough to hold the fields below
#define FADT_DSDT 40
#define FADT_PM1A_CNT 64
#define FADT_PM1B_CNT 68
#define MAX_PORT 0xFFFF

// The AML that names _S5_: NameOp, an optional root prefix, the name, then
// PackageOp, PkgLength, NumElements and the elements.
#define AML_NAME_OP 0x08
#define AML_ROOT_CHAR '\\'
#define AML_PACKAGE_OP 0x12
#define AML_ZERO_OP 0x00
#define AML_ONE_OP 0x01
#define AML_BYTE_PREFIX 0x0A
#define S5_NAME "_S5_"
#define S5_NAME_SIZE 4
#define PKG_LENGTH_EXTRA_SHIFT 6  // a PkgLength lead byte's top bits count the bytes after it
#define S5_MIN_ELEMENTS 2

// The PM1 control register.
#define SLP_TYP_SHIFT 10
#define SLP_TYP_MAX 7
#define SLP_TYP_BITS (SLP_TYP_MAX << SLP_TYP_SHIFT)
#define SLP_EN (1 << 13)

/// @brief Read a little-endian 16-bit value.
/// @param p The value's first byte.
/// @return The value.
static uint16_t get_u16(const uint8_t *p)
{
    return (uint16_t)(p[0] | p[1] << 8);
}

/// @brief Read a little-endian 32-bit value.
/// @param p The value's first byte.
/// @return The value.
static uint32_t get_u32(const uint8_t *p)
{
    return (uint32_t)get_u16(p) | (uint32_t)get_u16(p + 2) << 16;
}

/// @brief Do the size bytes at p match bytes?
/// @param p Memory to compare.
/// @param bytes Expected bytes, e.g. a signature (no NUL needed).
/// @param size Number of bytes to compare.
/// @return true if they all match.
static bool has_bytes(const uint8_t *p, const char *bytes, size_t size)
{
    for (size_t i = 0; i < size; i++) {
        if (p[i] != (uint8_t)bytes[i]) {
            return false;
        }
    }
    return true;
}

/// @brief Check an ACPI checksum.
/// @param p Start of the checksummed bytes.
/// @param size Number of bytes.
/// @return true if the bytes sum to 0 modulo 256.
static bool sums_to_zero(const uint8_t *p, size_t size)
{
    uint8_t sum = 0;

    for (size_t i = 0; i < size; i++) {
        sum = (uint8_t)(sum + p[i]);
    }
    return sum == 0;
}

/// @brief Search an area of physical memory for the RSDP.
/// @param map Gives access to physical memory.
/// @param pa Start of the area, 16-byte aligned.
/// @param size Size of the area in bytes.
/// @return The first 16-byte aligned RSDP with a valid checksum, or NULL.
static const uint8_t *search_rsdp(acpi_map_fn map, uint64_t pa, uint64_t size)
{
    const uint8_t *area = map(pa, size);

    if (area == NULL) {
        return NULL;
    }
    for (uint64_t at = 0; at + RSDP_SIZE <= size; at += RSDP_ALIGN) {
        if (has_bytes(area + at, RSDP_SIGNATURE, RSDP_SIGNATURE_SIZE) &&
            sums_to_zero(area + at, RSDP_SIZE)) {
            return area + at;
        }
    }
    return NULL;
}

/// @brief Find the RSDP in the first KiB of the EBDA, then in the BIOS
///        area.
/// @param map Gives access to physical memory.
/// @return The RSDP, or NULL if there is none.
static const uint8_t *find_rsdp(acpi_map_fn map)
{
    const uint8_t *bda = map(BDA_EBDA_SEGMENT, sizeof(uint16_t));
    uint64_t ebda = bda == NULL ? 0 : (uint64_t)get_u16(bda) << 4;
    const uint8_t *rsdp = NULL;

    if (ebda != 0) {
        rsdp = search_rsdp(map, ebda, EBDA_SEARCH_SIZE);
    }
    return rsdp != NULL ? rsdp : search_rsdp(map, BIOS_AREA_START, BIOS_AREA_SIZE);
}

/// @brief Map the ACPI table at pa and check it.
/// @param map Gives access to physical memory.
/// @param pa Physical address of the table.
/// @param signature Its expected 4-character signature.
/// @return The table, if it has this signature, a length that holds its
///         header, and bytes that sum to zero; otherwise NULL.
static const uint8_t *map_table(acpi_map_fn map, uint64_t pa, const char *signature)
{
    const uint8_t *header = map(pa, HEADER_SIZE);

    if (header == NULL || !has_bytes(header, signature, SIGNATURE_SIZE)) {
        return NULL;
    }
    uint32_t length = get_u32(header + HEADER_LENGTH);
    if (length < HEADER_SIZE) {
        return NULL;
    }
    const uint8_t *table = map(pa, length);
    return table != NULL && sums_to_zero(table, length) ? table : NULL;
}

/// @brief Get the length of an ACPI table from its header.
/// @param table A table that map_table() checked.
/// @return Its length in bytes, header included.
static uint32_t table_length(const uint8_t *table)
{
    return get_u32(table + HEADER_LENGTH);
}

/// @brief Find the FADT among the tables the RSDT lists.
/// @param map Gives access to physical memory.
/// @param rsdt A checked RSDT.
/// @return The first valid table with signature "FACP", or NULL.
static const uint8_t *find_fadt(acpi_map_fn map, const uint8_t *rsdt)
{
    uint32_t entries = (table_length(rsdt) - HEADER_SIZE) / RSDT_ENTRY_SIZE;

    for (uint32_t i = 0; i < entries; i++) {
        uint64_t pa = get_u32(rsdt + HEADER_SIZE + i * RSDT_ENTRY_SIZE);
        const uint8_t *fadt = map_table(map, pa, "FACP");
        if (fadt != NULL) {
            return fadt;
        }
    }
    return NULL;
}

/// @brief Read one SLP_TYP value, an integer no AML compiler writes in more
///        than a byte: Zero, One or BytePrefix and the byte.
/// @param aml AML bytecode.
/// @param size Bytes of aml.
/// @param[in,out] at Offset of the value; moved past it.
/// @param[out] type The value.
/// @return false if there is no such integer at *at or it is too big for
///         SLP_TYP.
static bool read_sleep_type(const uint8_t *aml, size_t size, size_t *at, uint8_t *type)
{
    if (*at >= size) {
        return false;
    }
    uint8_t op = aml[(*at)++];
    if (op == AML_ZERO_OP || op == AML_ONE_OP) {
        *type = op;
    } else if (op == AML_BYTE_PREFIX && *at < size) {
        *type = aml[(*at)++];
    } else {
        return false;
    }
    return *type <= SLP_TYP_MAX;
}

/// @brief Read the package after the name _S5_, if it is one jOS can read.
/// @param aml AML bytecode.
/// @param size Bytes of aml.
/// @param at Offset just past the name.
/// @param[out] typa SLP_TYPa, the package's first element.
/// @param[out] typb SLP_TYPb, its second.
/// @return false if there is no such package.
static bool read_s5_package(const uint8_t *aml, size_t size, size_t at, uint8_t *typa, uint8_t *typb)
{
    if (at >= size || aml[at++] != AML_PACKAGE_OP || at >= size) {
        return false;
    }
    at += 1 + (aml[at] >> PKG_LENGTH_EXTRA_SHIFT);
    if (at >= size || aml[at++] < S5_MIN_ELEMENTS) {
        return false;
    }
    return read_sleep_type(aml, size, &at, typa) && read_sleep_type(aml, size, &at, typb);
}

/// @brief Is the name at offset at being defined, by NameOp or NameOp '\\'?
/// @param aml AML bytecode.
/// @param at Offset of the name.
/// @return true if NameOp (and maybe a root prefix) comes just before it.
static bool is_named(const uint8_t *aml, size_t at)
{
    return (at >= 1 && aml[at - 1] == AML_NAME_OP) ||
           (at >= 2 && aml[at - 1] == AML_ROOT_CHAR && aml[at - 2] == AML_NAME_OP);
}

/// @brief Search the DSDT's AML for Name (_S5_, Package () {...}).
///
/// The bytes _S5_ may also appear where the name is only used, so each
/// place they do is tried.
/// @param dsdt A checked DSDT.
/// @param[out] typa SLP_TYPa.
/// @param[out] typb SLP_TYPb.
/// @return false if no readable _S5_ package is found.
static bool find_s5_package(const uint8_t *dsdt, uint8_t *typa, uint8_t *typb)
{
    const uint8_t *aml = dsdt + HEADER_SIZE;
    size_t size = table_length(dsdt) - HEADER_SIZE;

    for (size_t at = 0; at + S5_NAME_SIZE <= size; at++) {
        if (has_bytes(aml + at, S5_NAME, S5_NAME_SIZE) && is_named(aml, at) &&
            read_s5_package(aml, size, at + S5_NAME_SIZE, typa, typb)) {
            return true;
        }
    }
    return false;
}

enum acpi_result_t acpi_find_s5(acpi_map_fn map, struct acpi_s5_t *s5)
{
    const uint8_t *rsdp = find_rsdp(map);
    if (rsdp == NULL) {
        return ACPI_NO_RSDP;
    }
    const uint8_t *rsdt = map_table(map, get_u32(rsdp + RSDP_RSDT), "RSDT");
    if (rsdt == NULL) {
        return ACPI_BAD_RSDT;
    }
    const uint8_t *fadt = find_fadt(map, rsdt);
    if (fadt == NULL) {
        return ACPI_NO_FADT;
    }
    if (table_length(fadt) < FADT_MIN_SIZE) {
        return ACPI_BAD_FADT;
    }
    uint32_t pm1a = get_u32(fadt + FADT_PM1A_CNT);
    uint32_t pm1b = get_u32(fadt + FADT_PM1B_CNT);
    if (pm1a == 0 || pm1a > MAX_PORT || pm1b > MAX_PORT) {
        return ACPI_BAD_FADT;
    }
    const uint8_t *dsdt = map_table(map, get_u32(fadt + FADT_DSDT), "DSDT");
    if (dsdt == NULL) {
        return ACPI_BAD_DSDT;
    }
    uint8_t typa;
    uint8_t typb;
    if (!find_s5_package(dsdt, &typa, &typb)) {
        return ACPI_NO_S5;
    }
    *s5 = (struct acpi_s5_t){.pm1a_cnt = (uint16_t)pm1a, .pm1b_cnt = (uint16_t)pm1b,
                             .slp_typa = typa, .slp_typb = typb};
    return ACPI_OK;
}

/// @brief Request a sleep state through one PM1 control register.
///
/// Keeps the register's other bits (SCI_EN among them), replaces SLP_TYP
/// and sets SLP_EN.
/// @param port The PM1a or PM1b control port.
/// @param type SLP_TYP value for that port.
static void request_sleep(uint16_t port, uint8_t type)
{
    uint16_t control = (uint16_t)(in_word(port) & ~SLP_TYP_BITS);

    out_word(port, (uint16_t)(control | type << SLP_TYP_SHIFT | SLP_EN));
}

void acpi_enter_s5(const struct acpi_s5_t *s5)
{
    request_sleep(s5->pm1a_cnt, s5->slp_typa);
    if (s5->pm1b_cnt != 0) {
        request_sleep(s5->pm1b_cnt, s5->slp_typb);
    }
}
