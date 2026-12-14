# Testing

## Commands

| Command | Runs | Time |
| ------- | ---- | ---- |
| `make test-unit` | The host unit tests and the image builder tests | ~1 s |
| `make test-e2e` | Builds the image, boots it in QEMU and drives the shell | ~50 s |
| `make test` | Both | ~50 s |
| `make coverage` | The unit tests again with clang coverage, and a per-file report | a few s |

`make coverage` uses `xcrun llvm-cov`, so it runs on macOS only. The other
targets need only a host C compiler, Python 3 and QEMU.

> **Close `make run` first.** A QEMU started by `make run` holds a write
> lock on `build/jos.img`, and the end-to-end tests then fail at once
> because QEMU cannot open the image. The tests themselves never modify
> the image: most boot it with `snapshot=on`, and the ones that need writes
> to last boot a copy.

## The layers

| Test | Kind | What it covers |
| ---- | ---- | -------------- |
| [tests/test_fat16.c](../tests/test_fat16.c) | C on the host | `fat16.c`: mounting, lookups, reads at every offset and size, corrupt boot sectors and chains, disk errors |
| [tests/test_fat16_write.c](../tests/test_fat16_write.c) | C on the host, then `fsck` | `fat16_write.c`: creating, writing, emptying and removing files, full disk and directory, bad requests, and a failed disk read or write at every step of each operation |
| [tests/test_ata.c](../tests/test_ata.c) | C on the host | `ata.c` against a simulated drive: IDENTIFY, reads and writes, batching, cache flushes, bounds, errors, hangs and resets |
| [tests/test_exec_args.c](../tests/test_exec_args.c) | C on the host | `exec_args.c`: argument limits and the stack layout `main` sees |
| [tests/test_vm.c](../tests/test_vm.c) | C on the host | `vm.c`: the kernel map's 2 MiB pages, the shared kernel half, the user layout and its guard page, user pointer checks, fork's copy, freeing, and running out of memory at every allocation |
| [tests/test_acpi.c](../tests/test_acpi.c) | C on the host | `acpi.c`: finding the RSDP, RSDT, FADT and the DSDT's `_S5_` package in a fake physical memory, corrupt and truncated tables, and the port writes that power off |
| [tests/test_mkimg.py](../tests/test_mkimg.py) | Python `unittest` | `tools/mkimg.py`: 8.3 names, CHS encoding, image layout and FAT16 sizing, rejected inputs |
| [tests/test_e2e.py](../tests/test_e2e.py) | Python + QEMU, then `fsck` | The whole system through the shell: boot, every program, process life cycle, exit statuses, `>` and `rm`, the file calls (through `filetest`), process memory (through `memtest`), powering off and failing to, files surviving a reboot, running in 3 MiB of RAM, and a CPU without the features the loader needs |

The C tests are built with `-fsanitize=address,undefined`, so a buffer
overrun or undefined behaviour fails the run even when the checks pass.
Line coverage of `fat16.c`, `fat16_write.c`, `ata.c`, `exec_args.c`,
`vm.c` and `acpi.c` is about 97%.

### Why kernel code can run on the host

`fat16.c`, `fat16_write.c`, `ata.c`, `exec_args.c`, `vm.c` and `acpi.c`
avoid the kernel's headers that clash with the C library, so a normal
compiler can build them:

- **`fat16.c`** depends only on `<stdint.h>` and `<stdbool.h>`, and reads
  sectors through a callback. The test passes a fake disk, a byte array
  that can fail one chosen sector and that counts reads, including any read
  past the end. The fixture image is built by
  [tests/make_fixture.py](../tests/make_fixture.py) with `mkimg.py` itself.
  It holds `HELLO.TXT`, `PATTERN.BIN` (3000 bytes the test can recompute)
  and an empty file.
- **`fat16_write.c`** is tested with `fat16.c`, on a private copy of the
  same fixture for each test. The fake disk counts reads and writes and can
  fail one chosen call of either kind. Results are checked three ways:
  - files are read back through the same mount and again after a fresh
    one, so neither stale caches nor data that never reached the disk can
    pass;
  - `image_check()` in [tests/fat_image.c](../tests/fat_image.c) parses the
    FAT and root directory itself, not through `fat16.c`, and counts files
    whose chain does not match their size,
    clusters in use by no file, and FAT copies that disagree;
  - `make test-unit` runs `fsck_msdos -n` (or `fsck.fat -n`) on three
    partitions the test saves in `build/test/fsck/`: a mix of changes, a full
    disk and a full root directory. `fsck_msdos` notices a size that
    disagrees with a chain, but not FAT copies that differ, which is why
    `image_check()` checks those.

  The fault tests run each operation once per disk read or write it makes,
  failing that one, and check the volume after each run.
- **`ata.c`** needs only `io.h` and `print.h`. The test defines `in_byte`,
  `out_byte`, `in_words`, `out_words` and `printk` itself, as a model of an
  ATA drive that:
  - keeps BSY/DRQ/ERR status, and stays busy for a while after taking each
    written sector;
  - ignores register writes while busy, as real drives do;
  - handles IDENTIFY, READ SECTORS, WRITE SECTORS, FLUSH CACHE and software
    reset;
  - holds written sectors in a write cache until a flush;
  - can be configured as absent, ATAPI, spinning up, failing a sector (a
    read before its data, a write after it), failing a flush, hanging, or
    dead.

  The test then checks what the driver did: commands issued, batch sizes,
  flushes, resets, ignored writes and messages printed.
- **`exec_args.c`** is pure computation on buffers.
- **`vm.c`** takes only constants from `memory.h` and `ASSERT` from
  `debug.h`, and zeroes and copies pages with its own loops rather than
  `klib.h`. The test defines `kalloc`, `kfree` and `error_check` itself.
  Its frames come from a static arena that:
  - fills each new frame with garbage, so a missing zeroing shows;
  - rejects a free of anything it did not hand out, or of a frame twice;
  - counts the frames out, so leaks show;
  - can be told to fail after any number of allocations.

  Host pointers stand in for kernel addresses: `P2V` and `V2P` are plain
  unsigned arithmetic, so the page tables hold "physical" addresses that
  convert straight back to the arena. The test reads the tables with its
  own walker rather than `vm.c`'s.
- **`acpi.c`** reads physical memory through a callback and needs only
  `io.h`. The test lays the ACPI tables out in a byte array standing in for
  physical memory, and its callback hands out a heap copy of exactly the
  bytes asked for, so AddressSanitizer catches any read past a mapping. It
  defines `in_word` and `out_word` as two fake PM1 control registers that
  log every write. See [power off](power.md#tests).

### The QEMU harness

[tests/qemu_vm.py](../tests/qemu_vm.py) runs QEMU with no display and
controls it over QMP, QEMU's JSON control socket:

- **Typing:** `type(text)` sends each character as a key press (`sendkey`),
  including shifted symbols such as `$` and `?`. A character with no key
  mapping raises an error instead of being silently dropped.
- **Reading the screen:** `screen()` dumps the 80x25 VGA text buffer at
  physical `0xb8000` with `pmemsave` and decodes it into lines.
- **Commands:** `run_command(cmd)` types the command, waits until the
  echoed line appears, presses Enter, waits for the next prompt, and
  returns the lines in between.
- **Power-off:** `wait_for_shutdown()` waits for QMP's `SHUTDOWN` event and
  for QEMU to exit, and returns the event's reason: `guest-shutdown` for an
  ACPI power-off, `guest-reset` for a triple fault (`-no-reboot` turns
  resets into exits). `QemuVM(..., acpi=False)` boots with
  `-machine acpi=off`, a machine without ACPI tables.

`ShellTest` boots one VM for the whole class and runs commands in it.
`ConsoleTest` boots a fresh VM per test for tests that clear the screen,
which would wipe what other tests read off the shared one. `PowerTest` does
the same for tests that run `shutdown`.
`BootEnvironmentTest` boots a fresh VM per test with a different RAM size
or CPU model. `WritableDiskTest` copies the image and boots the copy with
`snapshot=False`, so what the guest writes stays on it. One test writes
files, quits QEMU and boots the copy again to read them back. Another runs
`filetest` and the shell's `>` and `rm`, then checks the copy from the
host: the FAT copies must match, and `fsck_msdos -n` (or `fsck.fat -n`)
must find the partition clean. Without either fsck, that test is reported
as skipped after the FAT copy check. The environment variables `JOS_IMAGE` and `QEMU_CPU` override
the image and the CPU model, which is useful for testing a copy of the image.

## Writing a test

- **Name the behaviour:** for example
  `test_reads_off_the_disk_are_refused`.
- **Write it first** and watch it fail for the right reason before changing
  the code.
- **Host tests** use the `CHECK(cond)` macro, which counts failures and
  keeps going. `main` prints `checks, failures` and exits non-zero on any
  failure.
- **New host-tested modules:** for `foo.c`, add `tests/test_foo.c`, append
  `foo` to `UNIT_TESTS`, and add a line running it to the `test-unit` and
  `coverage` targets in the [Makefile](../Makefile). A pattern rule builds
  `tests/test_foo.c` together with `foo.c`.
- **End-to-end tests** for a new program go in `ShellTest`. A test there
  that makes files must remove them again (`self.addCleanup`), because the
  VM is shared and the `ls` test checks every file on the disk. Tests that
  clear the screen go in `ConsoleTest`, ones that power off in `PowerTest`,
  boot conditions (RAM, CPU, disk) in `BootEnvironmentTest`, and tests that
  need writes to last in `WritableDiskTest`.

## Debugging

- **Console mirror.** Everything the kernel and programs print also goes to
  I/O port `0xe9`. `make run` passes `-debugcon stdio`, so it appears in
  your terminal and survives a screen that scrolled or a hung machine.
  Bochs shows it too (`port_e9_hack` in [bochsrc](../bochsrc)).
- **Bochs** (`make bochs`) emulates the hardware differently from QEMU and
  is worth a run after changing the boot path or the ATA driver. To run it
  without a window, use a copy of `bochsrc` with
  `display_library: nogui`.
- **Kernel panics** print the vector, error code, `RIP` and `CR2`. Look the
  `RIP` up in `build/kernel/kernel.elf`:
  `x86_64-elf-objdump -d build/kernel/kernel.elf | less`.
- **Disk problems** print an `[ata] ...` line with the drive's status and
  error registers before the failure is reported upward.
- **Build artifacts** are kept: each ELF under `build/` has symbols, and
  `.SECONDARY` in the Makefile stops make from deleting them.
