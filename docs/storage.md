# Storage

The boot disk is read and written through three layers:

```
user programs        openu / createu / readu / writeu / removeu / readdiru / execu
      │
file.c               file descriptors, open files, the console   (kernel only)
      │
fat16.c              FAT16 mounting and reading, over a sector-read callback
fat16_write.c        creating, writing and removing files         (kernel only)
      │
ata.c                polled ATA PIO driver, primary master, LBA28
      │
disk
```

`fat16.c` and `ata.c` are also linked into the boot loader, so the loader
and the kernel read the disk with the same code (see
[boot](boot.md#4-loader-c-stage)). The loader leaves out `fat16_write.c`.

## Disk layout

[tools/mkimg.py](../tools/mkimg.py) writes the whole image directly. It
needs no mounting, `mtools` or root.

| LBA | Contents |
| --- | -------- |
| 0 | MBR: `boot.bin` plus one partition entry (type `0x06`, FAT16, active) |
| 1-62 | Stage 2 loader with its C stage appended (`loader.bin`) |
| 63 to end | FAT16 partition |

The geometry is `DISK_CYLINDERS` (16) × 16 heads × 63 sectors, which gives
16128 sectors, or 8064 KiB.

`mkimg.py` lays out the FAT16 volume like this:

- **Boot sector:** 1 reserved sector holding the BPB, volume label `JOS`.
- **FATs:** 2 copies, each just large enough for the cluster count.
- **Root directory:** 512 entries (32 sectors). The first entry is the
  volume label, and files follow in the order given.
- **Data:** each file is stored in consecutive clusters with an ordinary
  FAT chain.

`mkimg.py` uses the smallest cluster size that gives a valid FAT16 volume
(4085 to 65524 clusters). On the 8 MiB image that is one sector per
cluster. Names must be 8.3 using `A-Z 0-9 _ -`; `mkimg.py` rejects anything
else, and duplicate names too.

The Makefile puts these files on the disk:

- `KERNEL.BIN`.
- Every program in `USER_PROGS`, stored under its name in upper case
  (`init` → `INIT`).
- Every regular file directly under `rootfs/`, such as `MOTD.TXT`.

## ATA driver

[ata.c](../ata.c) drives the primary ATA master with polled PIO. It has three
entry points, declared in [ata.h](../ata.h):

```c
uint32_t ata_init(void);                                  // size in sectors, or 0 if no disk
bool     ata_read(uint32_t lba, uint32_t count, void *buffer);
bool     ata_write(uint32_t lba, uint32_t count, const void *buffer);
```

### Registers

| Port | Read | Write |
| ---- | ---- | ----- |
| `0x1f0` | data (16-bit) | data |
| `0x1f1` | error | |
| `0x1f2` | | sector count (0 means 256) |
| `0x1f3`-`0x1f5` | | LBA bits 0-23 |
| `0x1f6` | | drive select: `0xe0` = master, LBA, plus LBA bits 24-27 |
| `0x1f7` | status | command |
| `0x3f6` | alternate status (no side effects) | device control: `nIEN` (0x02), `SRST` (0x04) |

Port I/O goes through `in_byte`, `out_byte`, `in_words` (`rep insw`) and
`out_words` (a loop of single `outsw`, since some drives cannot take words
back to back from `rep outsw`), declared in [io.h](../io.h) and implemented
in [klib_asm.asm](../klib_asm.asm).

### Detecting the disk

`ata_init()`:

1. Sets `nIEN`, so the drive raises no interrupts. IRQ 14 is masked at the
   PIC anyway, and every transfer is polled.
2. Reads the status. `0xff` means nothing is attached (a floating bus).
3. Waits for `BSY` to clear. A drive still spinning up ignores register
   writes, so nothing is written before this.
4. Selects the master and sends IDENTIFY (`0xec`). A status of 0, an error,
   or an ATAPI signature in the LBA registers means "no disk".
5. Reads the 256 IDENTIFY words. Words 60-61 hold the LBA28 sector count,
   capped at 2^28.

### Reading

`ata_read()` refuses any range that is not wholly on the disk, before
sending anything. It then reads in commands of at most 255 sectors (the
count register is 8 bits). For each command it:

1. Checks the drive is idle (`ready_for_command()`): not busy, no error, no
   data pending. If the drive is not idle, it is left over from an earlier
   failure, so the driver logs it and resets the drive.
2. Writes the drive select and LBA registers and sends READ SECTORS
   (`0x20`).
3. For each sector, waits about 400 ns (four alternate-status reads), polls
   until `BSY` clears and `DRQ` is set, and reads 256 words.

Polling gives up after 1,000,000 status reads. On an error, a drive fault or
a timeout, the driver prints the status and error registers and does a
software reset (`SRST` held, released, a recovery wait, then a wait for
`BSY`), so the next command starts clean. Delays are counted in
alternate-status reads, assuming each takes at least 100 ns.

### Writing

`ata_write()` checks the range and splits it into commands the same way,
but sends WRITE SECTORS (`0x30`). For each sector it waits for `DRQ`,
writes 256 words, then waits for `BSY` to clear: a drive reports a bad
write only after it has taken the data, so this is where an error on that
sector shows up, including the last one.

After the last command it sends FLUSH CACHE (`0xe7`) and waits for it.
Drives acknowledge a write once it is in their cache, so only after the
flush is the data on the medium, and only then does `ata_write()` return
true. Failures are handled as for reads: the message names the sector and
the drive is reset. Sectors before the failing one may already be written.

Not supported: the slave drive, the secondary bus, LBA48 (disks larger than
128 GiB), DMA and drive interrupts.

## FAT16 reader

[fat16.c](../fat16.c) knows nothing about ATA. It reads through a callback:

```c
typedef bool (*fat16_read_fn)(uint32_t lba, uint32_t count, void *buffer);
typedef bool (*fat16_write_fn)(uint32_t lba, uint32_t count, const void *buffer);
struct fat16_disk_t { fat16_read_fn read; uint32_t sector_count; fat16_write_fn write; };
```

The kernel passes `{ ata_read, ata_init(), ata_write }`. The loader passes
`NULL` as the write function, which makes the volume read-only. The unit tests pass a fake disk that can
fail chosen sectors. The module depends only on `<stdint.h>` and
`<stdbool.h>`, so it also compiles on the host. Helpers shared with the
write side are declared in [fat16_internal.h](../fat16_internal.h).

### Mounting

`fat16_mount()` treats everything on disk as untrusted:

- **The MBR** needs its `0x55aa` signature, and partition 0 must be non-empty
  and lie on the disk.
- **The boot sector** needs its signature and sane BPB fields: 512-byte
  sectors, a power-of-two cluster size of at most 128 sectors, 1 to 4 FATs,
  and a whole number of root directory sectors.
- **The geometry** is computed in 64 bits. The volume must fit in the
  partition, the cluster count must be in the FAT16 range (4085-65524), and
  the FAT must have an entry for every cluster.

`struct fat16_volume_t` then holds the LBAs of the FAT, root directory and
data area, plus two one-sector caches: one for FAT sectors and one for
directory and partial data sectors.

### Looking up files

| Function | Returns |
| -------- | ------- |
| `fat16_find(vol, path)` | root directory index of a regular file, `FAT16_NOT_FOUND` (-1), or `FAT16_IO_ERROR` (-2) |
| `fat16_entry(vol, index, &entry)` | copies one directory entry |
| `fat16_next_entry(vol, start)` | next listable entry (file or directory), for `readdir` |
| `fat16_format_name(&entry, out)` | `"NAME.EXT"` for display |

Lookups work only in the root directory. A path is one 8.3 name in any case
(`ls`, `motd.txt`, `KERNEL.BIN`): 1-8 name characters, optionally a dot and
1-3 extension characters, using letters, digits, `_` and `-`. Anything else,
including a leading `/`, is simply not found.

The scan skips deleted entries, long-file-name entries and the volume
label, and it stops at the first never-used entry (name byte `0x00`), as
FAT requires. Lookups only match regular files, not directories.

### Reading files

`fat16_read(vol, &entry, offset, buf, size)` copies up to `size` bytes from
`offset`. It returns the count, 0 at or past the end of the file, or -1. It
checks the cluster chain as it goes:

- **A file cannot be bigger than the volume.** If the directory entry claims
  more clusters than the volume has, the read fails before following any
  link. This also bounds every chain walk.
- **Every cluster it reaches must be a data cluster.** A free, reserved or
  out-of-range link fails the read, so a corrupt FAT can never send reads
  outside the data area or outside the caller's buffer.
- **A read that reaches end of file checks the chain ends there.** The
  file's last cluster must link to end-of-chain. A loop or an over-long
  chain fails at that point.
- **Only the links a read needs are followed.** Reading a file piece by
  piece does not re-check the whole chain each time. The flip side is that
  a read before a break in the chain succeeds; only reads that reach the
  break fail.

Whole sectors are read straight into the caller's buffer; partial sectors go
through the data cache.

## Writing files

[fat16_write.c](../fat16_write.c), declared in
[fat16_write.h](../fat16_write.h), changes the root directory of a volume
mounted with a write function. The kernel reaches it through
[file descriptors](#file-descriptors).

| Function | Does | Returns |
| -------- | ---- | ------- |
| `fat16_create(vol, path)` | makes an empty file, or empties the existing one and frees its clusters | its root directory index |
| `fat16_write(vol, index, offset, buf, size)` | writes at `offset` (at most the file's size), growing the file | `size` |
| `fat16_remove(vol, path)` | deletes the file and frees its clusters | 0 |

On failure they return `FAT16_NOT_FOUND` (-1), `FAT16_IO_ERROR` (-2, a disk
error or a corrupt chain), `FAT16_NO_SPACE` (-3, no free cluster or no free
root directory entry), `FAT16_INVALID` (-4, a bad 8.3 name, a hole, a file
past 4 GiB, or a name used by the volume label) or `FAT16_READ_ONLY` (-5).

New entries get the ARCHIVE attribute and zero dates, as `mkimg.py` writes
them; there is no clock to stamp them with. Free clusters are found by
scanning the FAT, starting after the last cluster handed out.

### Order of writes

Every change goes to the disk at once, through the same two caches the
reader uses: a sector is changed in its cache and written back, and the
cache is dropped if the write fails. The writes are ordered so that a file
never points at a free cluster:

- **Growing a file:** the new clusters are allocated as a separate chain
  that no file reaches, the data is written, and only then is the chain
  linked onto the file's last cluster and the new size recorded.
- **Emptying or removing a file:** its entry is changed (size 0, or marked
  deleted) before its clusters are freed.
- **FAT updates** go to every copy of the FAT. If one copy cannot be
  written, the copies already written get the old value back, so the copies
  never disagree.

### When a disk write fails

`fat16_write` is all or nothing: if any step fails, it frees the clusters it
allocated and unlinks them, and the file keeps its old size. Bytes it had
already overwritten in place stay overwritten. A failure while freeing
clusters (in `fat16_create` or `fat16_remove`) stops part way: the file is
already emptied or gone, and the clusters not yet freed are lost until a
`fsck` reclaims them. They are never in use by two files.

The unit tests check this by failing each disk read and write of each
operation in turn (see [testing](testing.md)).

Not supported: subdirectories, long names, timestamps, and writing past the
end of a file (holes).

## File descriptors

[file.c](../file.c) sits on top of FAT16 and is what the system calls use:

- **Per process:** `files[16]` in `struct process_t`, a table of pointers.
- **System-wide:** 64 open-file descriptions (`struct file_t`). Each is
  either the console or a disk file, and holds a position and a reference
  count. A disk file's description holds its root directory index, not a
  copy of its entry.

`fork()` copies the pointers and bumps the reference counts, so a parent and
child share positions, as on UNIX. `close` drops one reference, `exit`
closes every descriptor, and a description is freed when its last
reference goes. `exec` keeps open files, which is how the shell hands a
program a file as its output. A new descriptor is always the lowest free
one.

### The console

When the kernel starts `INIT` it gives it descriptors 0, 1 and 2, all
sharing one console description; every other process inherits them through
`fork`. Writing to the console prints in yellow (and copies to port `0xe9`).
Three characters are not printed: `\n` starts a new line, `\b` erases the
last character, and a form feed (`\f`, `CLEAR_SCREEN` in `lib.h`) clears
the screen and starts again at the top left. Reading the console fails:
keys still come from `keyboard_readu`.

### Disk files

Every disk descriptor can both read and write:

- **`openu(path)`** opens an existing file at position 0.
- **`createu(path)`** creates the file, or empties it if it exists. It
  checks for a free descriptor and description first, so it never empties a
  file it then cannot open.
- **`writeu(fd, buf, size)`** writes at the position, growing the file,
  and moves the position on. It is all or nothing (see
  [Writing files](#writing-files)).
- **`removeu(path)`** fails while any description has the file open. FAT has
  no way to keep a removed file's clusters for the processes still using it,
  so it refuses instead, as Windows does.

Each read, write and size request looks up the file's directory entry again.
Its size and first cluster change as it is written, so a description never
works from a stale copy. If one descriptor empties a file with `createu`,
the others see it empty. A position left past the new end reads nothing,
and writing there fails, since FAT16 files cannot have holes.

A system call runs with interrupts off, so no two of these operations ever
interleave, and the FAT16 code needs no locking.

| Kernel function | Used by |
| --------------- | ------- |
| `init_fs()` | boot: `ata_init`, `fat16_mount` with `ata_write`, prints the disk size |
| `file_open_console(proc)` | `INIT`'s descriptors 0-2 |
| `file_open/create/read/write/size/close` | the file system calls |
| `file_remove(path)` | `removeu` |
| `file_readdir(cursor, &dirent)` | `readdiru`; -1 on a disk error |
| `file_stat_size`, `file_load` | `exec` and loading `INIT` |

A disk error, a missing file and a full disk all come back to user programs
as -1 (except `readdir`, which reports disk errors separately). The
`[ata] ...` console line shows what actually happened when the disk failed.
