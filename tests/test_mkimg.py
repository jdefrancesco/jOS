#!/usr/bin/env python3
"""Unit tests for tools/mkimg.py (the FAT16 reading side is covered by test_fat16.c)."""
import os
import struct
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
import mkimg  # noqa: E402

CYLINDERS = 8


class ShortNameTest(unittest.TestCase):
    def test_pads_and_uppercases(self) -> None:
        self.assertEqual(mkimg.to_83("ls"), b"LS         ")
        self.assertEqual(mkimg.to_83("kernel.bin"), b"KERNEL  BIN")

    def test_rejects_invalid_names(self) -> None:
        for bad in ["", ".bin", "toolongname", "a.long", "a.", "sp ace", "a/b", "x.y.z"]:
            with self.subTest(name=bad), self.assertRaises(mkimg.ImageError):
                mkimg.to_83(bad)


class ChsTest(unittest.TestCase):
    def test_encodes_small_lbas(self) -> None:
        self.assertEqual(mkimg.chs(0), bytes([0, 1, 0]))
        self.assertEqual(mkimg.chs(63), bytes([1, 1, 0]))
        self.assertEqual(mkimg.chs(16 * 63), bytes([0, 1, 1]))

    def test_saturates_past_cylinder_1023(self) -> None:
        self.assertEqual(mkimg.chs(1024 * 16 * 63), bytes([0xFE, 0xFF, 0xFF]))


class ImageTest(unittest.TestCase):
    def build(self, files: list[tuple[bytes, bytes]], stage2: bytes = b"") -> bytearray:
        return mkimg.build_image(b"\xEB\xFE", stage2, CYLINDERS, files)

    def test_layout_has_mbr_partition_and_fat16(self) -> None:
        image = self.build([(mkimg.to_83("a"), b"x")])
        self.assertEqual(len(image), CYLINDERS * mkimg.HEADS * mkimg.SPT * mkimg.SECTOR)
        self.assertEqual(image[510:512], b"\x55\xAA")
        lba, size = struct.unpack_from("<II", image, 0x1BE + 8)
        self.assertEqual(lba, mkimg.PART_LBA)
        self.assertEqual(lba + size, len(image) // mkimg.SECTOR)
        bpb = image[lba * mkimg.SECTOR:(lba + 1) * mkimg.SECTOR]
        self.assertEqual(bpb[54:62], b"FAT16   ")
        self.assertEqual(bpb[510:512], b"\x55\xAA")

    def test_cluster_count_is_in_fat16_range(self) -> None:
        _, _, _, clusters = mkimg.fat16_layout(CYLINDERS * mkimg.HEADS * mkimg.SPT - mkimg.PART_LBA)
        self.assertGreaterEqual(clusters, mkimg.FAT16_MIN_CLUSTERS)
        self.assertLessEqual(clusters, mkimg.FAT16_MAX_CLUSTERS)

    def test_rejects_stage2_that_overlaps_partition(self) -> None:
        with self.assertRaises(mkimg.ImageError):
            self.build([], stage2=b"\0" * (mkimg.PART_LBA * mkimg.SECTOR))

    def test_rejects_boot_code_in_partition_table(self) -> None:
        with self.assertRaises(mkimg.ImageError):
            mkimg.build_mbr(b"\x90" * 500, 100)

    def test_rejects_duplicate_names(self) -> None:
        name = mkimg.to_83("dup")
        with self.assertRaises(mkimg.ImageError):
            self.build([(name, b"1"), (name, b"2")])

    def test_rejects_tiny_partitions(self) -> None:
        with self.assertRaises(mkimg.ImageError):
            mkimg.fat16_layout(1000)


if __name__ == "__main__":
    unittest.main(verbosity=2)
