#!/usr/bin/env python3
"""Build the FAT16 fixture image used by tests/test_fat16.c.

The contents are deterministic so the C test can recompute them:
    HELLO.TXT   "hello, jOS\n"
    PATTERN.BIN 3000 bytes, byte i == (i * 7 + 3) & 0xFF  (spans 6 clusters)
    EMPTY       0 bytes
"""
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
import mkimg  # noqa: E402

PATTERN_SIZE = 3000
FIXTURE_CYLINDERS = 8


def pattern_bytes(size: int) -> bytes:
    return bytes((i * 7 + 3) & 0xFF for i in range(size))


def main(out_path: str) -> int:
    files = [
        (mkimg.to_83("hello.txt"), b"hello, jOS\n"),
        (mkimg.to_83("pattern.bin"), pattern_bytes(PATTERN_SIZE)),
        (mkimg.to_83("empty"), b""),
    ]
    image = mkimg.build_image(b"", b"", FIXTURE_CYLINDERS, files)
    with open(out_path, "wb") as fh:
        fh.write(image)
    return 0


if __name__ == "__main__":
    if len(sys.argv) != 2:
        print("usage: make_fixture.py OUT.img", file=sys.stderr)
        sys.exit(2)
    sys.exit(main(sys.argv[1]))
