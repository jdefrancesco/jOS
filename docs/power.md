# Power off

`shutdown` turns the machine off. A PC has no instruction for that. The
chipset's power management block does it when told to enter sleep state
S5, "soft off". Which I/O port to write and which value to write differ
from chipset to chipset, and the firmware describes both in its ACPI
tables. jOS reads those tables instead of using emulator-specific ports,
so the same code works on QEMU, Bochs and PCs whose firmware follows
ACPI 1.0.

```
user/shutdown        shutdownu()                      system call 18
      │
syscall.c            sys_shutdown: find S5, enter it, wait a second
      │
acpi.c               RSDP ─► RSDT ─► FADT ─► DSDT's _S5_ package
      │                 then a write to the PM1 control port(s)
chipset              power off: QEMU and Bochs exit
```

[acpi.c](../acpi.c), declared in [acpi.h](../acpi.h), has two functions:

| Function | Does | Returns |
| -------- | ---- | ------- |
| `acpi_find_s5(map, &s5)` | walks the tables to the PM1 control ports and the S5 sleep types | `ACPI_OK`, or which step failed (`ACPI_NO_RSDP`, `ACPI_BAD_RSDT`, `ACPI_NO_FADT`, `ACPI_BAD_FADT`, `ACPI_BAD_DSDT`, `ACPI_NO_S5`) |
| `acpi_enter_s5(&s5)` | writes the sleep type and SLP_EN to the ports | nothing; the power goes a moment later, if at all |

`map(pa, size)` returns where the kernel can read `size` bytes of physical
memory at `pa`, or NULL. The kernel passes `phys_to_virt` from
[memory.c](../memory.c). It returns the address in the
[kernel map](memory.md#kernel-address-space), or NULL for a range the
kernel map does not cover, so a table pointer into unmapped memory fails
the search instead of faulting. The unit test passes a fake instead.

## The tables

Every table except the RSDP starts with a 36-byte header: a 4-byte
signature, the table's length in bytes (header included), a revision and a
checksum byte. A table is valid when all of its bytes sum to 0 modulo 256.

| Table | Found through | What jOS reads | Checks |
| ----- | ------------- | -------------- | ------ |
| RSDP | the signature `RSD PTR ` on a 16-byte boundary, in the first KiB of the EBDA (its segment is the 16-bit word at physical `0x40E`), then in `0xE0000`-`0xFFFFF` | the RSDT's address, at offset 16 | its first 20 bytes sum to 0 |
| RSDT | the RSDP | the other tables' 32-bit addresses, after the header | signature, length of at least 36, checksum |
| FADT (signature `FACP`) | the first valid `FACP` in the RSDT | the DSDT's address (offset 40), `PM1a_CNT_BLK` (64), `PM1b_CNT_BLK` (68) | signature, checksum, length of at least 72, a PM1a port, ports below `0x10000` |
| DSDT | the FADT | the `_S5_` package | signature, length, checksum |

All of these come from the firmware, so nothing is trusted. Every read stays
inside the bytes `map` returned. An RSDT entry that points at unmapped
memory, at another kind of table, or at a table that fails its checksum is
skipped, and the search goes on to the next entry.

On QEMU's default machine, which the tests use, the RSDP is in the BIOS area
and the RSDT lists the FADT, `APIC`, `HPET` and `WAET`. The tables sit at
the top of RAM, just under 1 GiB with `-m 1024`.

## Finding `_S5_` in the DSDT

Most of the DSDT is AML, bytecode that an ACPI interpreter would run. jOS
has no interpreter. It looks for the bytes of one declaration,
`Name (_S5_, Package () {...})`. Here is QEMU's, as it appears in memory:

```
08              NameOp
                (a 5C, '\', here would name it from the root, as Bochs does)
5F 53 35 5F     "_S5_"
12              PackageOp
06              PkgLength: the top two bits count how many more length bytes follow
04              NumElements: jOS needs at least 2
00              SLP_TYPa: Zero
00              SLP_TYPb: Zero
00 00           two reserved elements jOS does not read
```

Each value must be `Zero` (`00`), `One` (`01`) or `BytePrefix` (`0A`)
followed by a byte, and at most 7, because the value has to fit in the
3-bit `SLP_TYP` field. Those are the only forms compilers emit for such
small constants. The bytes `_S5_` can also appear where the name is only
used, for example in a method call, so the search checks each place they
appear until one holds a package it can read.

## Powering off

The PM1 control register is 16 bits wide:

| Bits | Field | Meaning |
| ---- | ----- | ------- |
| 0 | `SCI_EN` | the chipset is in ACPI mode |
| 10-12 | `SLP_TYP` | which sleep state to enter, as the `_S5_` package gives it |
| 13 | `SLP_EN` | write 1 to enter that state |

`acpi_enter_s5` reads PM1a's control register, replaces `SLP_TYP`, sets
`SLP_EN` and writes it back with `out_word`. It does the same for PM1b if
the FADT has one. The other bits, `SCI_EN` among them, are kept.

| Machine | PM1a control port | S5 sleep type |
| ------- | ----------------- | ------------- |
| QEMU (`pc`) | `0x604` | 0 |
| Bochs | `0xb004` | 0 |

The power does not go off at the instant of the write, so `sys_shutdown`
then sleeps for 100 ticks (one second), letting other processes run. If the
machine is still running after that, it returns -1, and the program
prints `shutdown: this machine cannot be powered off` and exits with
status 1. It also returns -1 at once if the tables cannot be read.

Nothing needs saving first, because every file write is on the disk before
`writeu` returns (see [storage](storage.md#order-of-writes)).

QEMU exits when the guest powers off. Bochs logs
`>>PANIC<< ACPI control: soft power off` and exits. Bochs always reports a
power-off that way: it is not an error.

## Limits

- **Tables inside the kernel map.** The kernel maps RAM from address 0 up
  to the last free frame, rounded up to 2 MiB and never past 1 GiB. QEMU
  puts its tables at the top of RAM, so with more than 1 GiB (for example
  `make run QEMU_MEM=2048`) they lie outside the map, and `shutdown` reports
  that it cannot power off.
- **ACPI 1.0 only.** jOS reads the RSDT and the FADT's 32-bit fields. It
  ignores the XSDT and the 64-bit fields that ACPI 2.0 added. Firmware that
  leaves the 32-bit ones empty is not supported.
- **`_S5_` in the DSDT only,** in the forms above. Firmware that declares it
  in an SSDT, or computes it in a method, is not supported.
- **No switch to ACPI mode.** On some PCs the chipset ignores `SLP_EN` until
  the OS writes the FADT's `ACPI_ENABLE` value to its `SMI_CMD` port and
  waits for `SCI_EN`. jOS skips that step. QEMU and Bochs power off without
  it.
- **Anyone may power off.** jOS has no users, so any process can call
  `shutdownu`.

## Tests

- [tests/test_acpi.c](../tests/test_acpi.c) lays the tables out in a fake
  physical memory. Each `map` call gets a heap copy of exactly the bytes it
  asked for, so AddressSanitizer reports any read past a mapping. The cases
  cover:
  - the RSDP in the EBDA or the BIOS area, including the last slot each
    area has room for;
  - bad checksums, signatures and lengths in every table;
  - RSDT entries to skip;
  - a PM1b block;
  - each AML form above, and every truncation of an `_S5_` declaration;
  - the port writes.

  The QEMU-like layout uses QEMU's own `_S5_` bytes.
- `PowerTest` in [tests/test_e2e.py](../tests/test_e2e.py):
  - runs `shutdown` and checks that QEMU stopped for a guest power-off
    (QMP's `SHUTDOWN` event with reason `guest-shutdown`), and not for a
    triple fault, which `-no-reboot` also turns into an exit;
  - boots with `-machine acpi=off`, which leaves no ACPI tables, and checks
    the message, the status and that the shell carries on.
