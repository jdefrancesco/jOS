#!/usr/bin/env python3
"""mkimg.py - build a bootable jOS disk image.

Disk layout (512-byte sectors, CHS geometry C x 16 heads x 63 sectors):

    LBA 0               MBR (boot.bin code + partition table we fill in)
    LBA 1 .. 62         stage 2 loader (loader.bin)
    LBA 63 .. end       FAT16 partition holding KERNEL.BIN and user programs

Everything is written directly; no mounting, mtools or FreeDOS required.

Usage:
    mkimg.py --out boot.img --mbr boot.bin --stage2 loader.bin \
             --cylinders 16 FILE[=NAME.EXT] ...
"""
import argparse
import os
import struct
import sys

SECTOR = 512
HEADS = 16
SPT = 63
PART_LBA = 63                 # first partition starts on cylinder 0, head 1
PART_TYPE_FAT16 = 0x06
MBR_CODE_MAX = 0x1BE          # bytes of boot code allowed before the partition table
RESERVED_SECTORS = 1
FAT_COUNT = 2
ROOT_ENTRIES = 512
DIR_ENTRY_SIZE = 32
MEDIA_FIXED_DISK = 0xF8
FAT16_MIN_CLUSTERS = 4085
FAT16_MAX_CLUSTERS = 65524
FAT16_EOC = 0xFFFF
ATTR_VOLUME_ID = 0x08
ATTR_ARCHIVE = 0x20
VOLUME_LABEL = b"JOS        "
VALID_NAME_CHARS = set("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")


class ImageError(Exception):
    pass


def to_83(name: str) -> bytes:
    """Convert 'ls' / 'kernel.bin' into the padded 11-byte FAT 8.3 form."""
    upper = name.upper()
    base, dot, ext = upper.partition(".")
    if not base or len(base) > 8 or len(ext) > 3 or (dot and not ext):
        raise ImageError(f"'{name}' is not a valid 8.3 file name")
    if not set(base + ext) <= VALID_NAME_CHARS:
        raise ImageError(f"'{name}' contains characters outside [A-Z0-9_-]")
    return base.ljust(8).encode() + ext.ljust(3).encode()


def chs(lba: int) -> bytes:
    """Encode an LBA as the 3-byte CHS tuple used in MBR partition entries."""
    cyl = lba // (HEADS * SPT)
    if cyl > 1023:
        return bytes([0xFE, 0xFF, 0xFF])
    head = (lba // SPT) % HEADS
    sector = lba % SPT + 1
    return bytes([head, sector | ((cyl >> 8) & 0x3) << 6, cyl & 0xFF])


def fat16_layout(total_sectors: int) -> tuple[int, int, int, int]:
    """Pick sectors-per-cluster and sectors-per-FAT for a FAT16 volume."""
    root_sectors = ROOT_ENTRIES * DIR_ENTRY_SIZE // SECTOR
    for spc in (1, 2, 4, 8, 16, 32, 64):
        spf = 1
        while True:
            data = total_sectors - RESERVED_SECTORS - root_sectors - FAT_COUNT * spf
            clusters = data // spc
            needed = -(-((clusters + 2) * 2) // SECTOR)
            if needed <= spf:
                break
            spf = needed
        if clusters < FAT16_MIN_CLUSTERS:
            raise ImageError(f"partition of {total_sectors} sectors is too small for FAT16")
        if clusters <= FAT16_MAX_CLUSTERS:
            return spc, spf, root_sectors, clusters
    raise ImageError("partition too large for FAT16")


def build_bpb(total_sectors: int, spc: int, spf: int) -> bytearray:
    bpb = bytearray(SECTOR)
    bpb[0:3] = b"\xEB\x3C\x90"
    bpb[3:11] = b"JOS 1.0 "
    small = total_sectors if total_sectors < 0x10000 else 0
    large = 0 if small else total_sectors
    struct.pack_into("<HBHBHHBHHHII", bpb, 11, SECTOR, spc, RESERVED_SECTORS, FAT_COUNT,
                     ROOT_ENTRIES, small, MEDIA_FIXED_DISK, spf, SPT, HEADS, PART_LBA, large)
    struct.pack_into("<BBBI", bpb, 36, 0x80, 0, 0x29, 0x4A4F5321)
    bpb[43:54] = VOLUME_LABEL
    bpb[54:62] = b"FAT16   "
    bpb[510:512] = b"\x55\xAA"
    return bpb


def dir_entry(name83: bytes, attr: int, cluster: int, size: int) -> bytearray:
    entry = bytearray(DIR_ENTRY_SIZE)
    entry[0:11] = name83
    entry[11] = attr
    struct.pack_into("<HI", entry, 26, cluster, size)
    return entry


def build_fat16(total_sectors: int, files: list[tuple[bytes, bytes]]) -> bytearray:
    """Return the bytes of a FAT16 volume containing `files` [(name83, data)]."""
    spc, spf, root_sectors, clusters = fat16_layout(total_sectors)
    cluster_bytes = spc * SECTOR
    if len(files) + 1 > ROOT_ENTRIES:
        raise ImageError("too many files for the root directory")

    volume = bytearray(total_sectors * SECTOR)
    volume[0:SECTOR] = build_bpb(total_sectors, spc, spf)

    fat = [0] * (clusters + 2)
    fat[0], fat[1] = 0xFF00 | MEDIA_FIXED_DISK, FAT16_EOC
    root = bytearray(root_sectors * SECTOR)
    root[0:DIR_ENTRY_SIZE] = dir_entry(VOLUME_LABEL, ATTR_VOLUME_ID, 0, 0)
    data_start = (RESERVED_SECTORS + FAT_COUNT * spf + root_sectors) * SECTOR

    next_cluster = 2
    seen = set()
    for slot, (name83, data) in enumerate(files, start=1):
        if name83 in seen:
            raise ImageError(f"duplicate file name {name83!r}")
        seen.add(name83)
        count = -(-len(data) // cluster_bytes)
        if next_cluster + count > clusters + 2:
            raise ImageError("volume is full")
        first = next_cluster if count else 0
        for i in range(count):
            cluster = next_cluster + i
            fat[cluster] = cluster + 1 if i + 1 < count else FAT16_EOC
            offset = data_start + (cluster - 2) * cluster_bytes
            chunk = data[i * cluster_bytes:(i + 1) * cluster_bytes]
            volume[offset:offset + len(chunk)] = chunk
        next_cluster += count
        root[slot * DIR_ENTRY_SIZE:(slot + 1) * DIR_ENTRY_SIZE] = dir_entry(
            name83, ATTR_ARCHIVE, first, len(data))

    fat_bytes = struct.pack(f"<{len(fat)}H", *fat)
    for copy in range(FAT_COUNT):
        offset = (RESERVED_SECTORS + copy * spf) * SECTOR
        volume[offset:offset + len(fat_bytes)] = fat_bytes
    root_offset = (RESERVED_SECTORS + FAT_COUNT * spf) * SECTOR
    volume[root_offset:root_offset + len(root)] = root
    return volume


def build_mbr(code: bytes, part_sectors: int) -> bytearray:
    if len(code) > SECTOR:
        raise ImageError("boot sector is larger than 512 bytes")
    mbr = bytearray(code.ljust(SECTOR, b"\0"))
    if any(mbr[MBR_CODE_MAX:510]):
        raise ImageError("boot code overlaps the partition table")
    last = PART_LBA + part_sectors - 1
    entry = bytes([0x80]) + chs(PART_LBA) + bytes([PART_TYPE_FAT16]) + chs(last)
    entry += struct.pack("<II", PART_LBA, part_sectors)
    mbr[MBR_CODE_MAX:MBR_CODE_MAX + 16] = entry
    mbr[510:512] = b"\x55\xAA"
    return mbr


def build_image(mbr_code: bytes, stage2: bytes, cylinders: int,
                files: list[tuple[bytes, bytes]]) -> bytearray:
    total = cylinders * HEADS * SPT
    max_stage2 = (PART_LBA - 1) * SECTOR
    if len(stage2) > max_stage2:
        raise ImageError(f"stage 2 is {len(stage2)} bytes; only {max_stage2} fit before the partition")
    part_sectors = total - PART_LBA
    image = bytearray(total * SECTOR)
    image[0:SECTOR] = build_mbr(mbr_code, part_sectors)
    image[SECTOR:SECTOR + len(stage2)] = stage2
    image[PART_LBA * SECTOR:] = build_fat16(part_sectors, files)
    return image


def parse_file_arg(arg: str) -> tuple[str, str]:
    path, sep, name = arg.partition("=")
    return path, (name if sep else os.path.basename(path))


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", required=True)
    ap.add_argument("--mbr", required=True, help="boot sector binary")
    ap.add_argument("--stage2", required=True, help="stage 2 loader binary")
    ap.add_argument("--cylinders", type=int, default=16)
    ap.add_argument("files", nargs="*", help="PATH[=NAME.EXT] to place in the root directory")
    args = ap.parse_args(argv)

    try:
        files = []
        for arg in args.files:
            path, name = parse_file_arg(arg)
            with open(path, "rb") as fh:
                files.append((to_83(name), fh.read()))
        with open(args.mbr, "rb") as fh:
            mbr = fh.read()
        with open(args.stage2, "rb") as fh:
            stage2 = fh.read()
        image = build_image(mbr, stage2, args.cylinders, files)
    except (ImageError, OSError) as err:
        print(f"mkimg: error: {err}", file=sys.stderr)
        return 1

    with open(args.out, "wb") as fh:
        fh.write(image)
    print(f"mkimg: wrote {args.out} ({len(image) // SECTOR} sectors, "
          f"geometry {args.cylinders}/{HEADS}/{SPT}, {len(files)} files)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
