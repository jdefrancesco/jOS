#ifndef _ACPI_H
#define _ACPI_H

/// @file
/// acpi - power the machine off the way its firmware's ACPI tables describe.

#include <stdint.h>

// How to enter S5 (soft off): the PM1 control ports, and the sleep type to
// write to each, from the DSDT's _S5_ package.
struct acpi_s5_t {
    uint16_t pm1a_cnt;
    uint16_t pm1b_cnt;  // 0 when the machine has no PM1b block
    uint8_t slp_typa;
    uint8_t slp_typb;
};

enum acpi_result_t {
    ACPI_OK,
    ACPI_NO_RSDP,   // no valid RSDP in the EBDA or the BIOS area
    ACPI_BAD_RSDT,  // the RSDP points at no valid RSDT
    ACPI_NO_FADT,   // the RSDT lists no valid FADT ("FACP")
    ACPI_BAD_FADT,  // the FADT is too short or has no usable PM1 ports
    ACPI_BAD_DSDT,  // the FADT points at no valid DSDT
    ACPI_NO_S5,     // the DSDT has no _S5_ package jOS can read
};

// Returns a pointer to size bytes of physical memory at pa, or NULL if
// they cannot all be read.
typedef const void *(*acpi_map_fn)(uint64_t pa, uint64_t size);

/// @brief Find how to power off, in the RSDP, RSDT, FADT and DSDT.
/// @param map Gives access to physical memory (phys_to_virt in the kernel).
/// @param[out] s5 Filled only when the result is ACPI_OK.
/// @return ACPI_OK, or the first thing that was missing or invalid.
enum acpi_result_t acpi_find_s5(acpi_map_fn map, struct acpi_s5_t *s5);
/// @brief Ask the chipset to power off.
///
/// It may take a moment; if it returns and the machine keeps running, the
/// request was ignored.
/// @param s5 What acpi_find_s5 found.
void acpi_enter_s5(const struct acpi_s5_t *s5);

#endif
