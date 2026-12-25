#!/usr/bin/env python3
"""Turn a full-flash PiBody UF2 into image/pico_img.bin for the flasher.

Usage: make_image.py firmware-1.1.uf2 --name "PiBody 1.1"
Needs: pip install littlefs-python

Layout: 4 KB header (see image_header_t in main/flasher.c), then the raw flash.
"""
import argparse
import hashlib
import pathlib
import re
import struct

from littlefs import LittleFS

FLASH_BASE = 0x10000000
FLASH_SIZE = 2 * 1024 * 1024
RP2040_FAMILY = 0xE48BFF56


def read_uf2(path):
    data = pathlib.Path(path).read_bytes()
    img = bytearray(b"\xff" * FLASH_SIZE)
    for i in range(0, len(data), 512):
        m0, m1, _flags, addr, size, _no, _total, family = struct.unpack("<8I", data[i:i + 32])
        if (m0, m1) != (0x0A324655, 0x9E5D5157):
            raise SystemExit(f"bad UF2 block at offset {i}")
        if family != RP2040_FAMILY:
            raise SystemExit(f"UF2 is not for RP2040 (family {family:#x})")
        off = addr - FLASH_BASE
        if off < 0 or off + size > FLASH_SIZE:
            raise SystemExit(f"block address {addr:#x} is outside the 2 MB flash")
        img[off:off + size] = data[i + 32:i + 32 + size]
    return bytes(img)


def count_files(img):
    """The filesystem runs from its first superblock to the end of flash."""
    for off in range(0, FLASH_SIZE, 4096):
        if img[off + 8:off + 16] == b"littlefs":
            fs = LittleFS(block_size=4096, block_count=(FLASH_SIZE - off) // 4096, mount=False)
            fs.context.buffer = bytearray(img[off:])
            fs.mount()
            return sum(len(files) for _, _, files in fs.walk("/"))
    raise SystemExit("no LittleFS in the image: a full image (firmware + files) is required")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    ap.add_argument("uf2")
    ap.add_argument("--name", required=True, help='shown on the display, e.g. "PiBody 1.1"')
    args = ap.parse_args()

    img = read_uf2(args.uf2)
    m = re.search(rb"MicroPython (v[0-9][^\0;]*? on \d{4}-\d\d-\d\d)", img)
    if not m:
        raise SystemExit("MicroPython version string not found")
    version, files = m.group(1), count_files(img)
    header = struct.pack("<4sII32s32s96s", b"PBF1", len(img), files,
                         hashlib.sha256(img).digest(), args.name.encode(), version)
    out = pathlib.Path(__file__).resolve().parent.parent / "image" / "pico_img.bin"
    out.parent.mkdir(exist_ok=True)
    out.write_bytes(header.ljust(4096, b"\xff") + img)
    print(f"{out}: {args.name}, MicroPython {version.decode()}, {files} files")


if __name__ == "__main__":
    main()
