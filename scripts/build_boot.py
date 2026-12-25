#!/usr/bin/env python3
"""Assemble a v3 boot.img from the stock header/ramdisk and a fresh Image.

Usage: build_boot.py <header_4k.bin> <ramdisk.bin> <Image> <out_boot.img>

- Header is the stock LineageOS 23.2 haydn boot header (v3, 4096 bytes).
- Only kernel_size (offset 8) and ramdisk_size (offset 12) are updated.
- Output: header + Image (padded to 4096) + ramdisk (padded to 4096).
- No AVB footer (bootloader is unlocked; same as the LXC worker's boot).
"""
import struct
import sys

PAGE = 4096


def align(n):
    return (n + PAGE - 1) & ~(PAGE - 1)


def main():
    header_path, ramdisk_path, image_path, out_path = sys.argv[1:5]
    with open(header_path, "rb") as f:
        header = bytearray(f.read())
    if len(header) != PAGE or header[:8] != b"ANDROID!":
        raise SystemExit("bad boot header")
    version, = struct.unpack_from("<I", header, 40)
    if version != 3:
        raise SystemExit(f"expected boot header v3, got {version}")
    old_k, old_r, _, hsz = struct.unpack_from("<4I", header, 8)
    with open(ramdisk_path, "rb") as f:
        ramdisk = f.read()
    with open(image_path, "rb") as f:
        kernel = f.read()
    if kernel[0x38:0x3c] != b"ARM\x64":
        raise SystemExit("Image: missing ARM64 magic at 0x38")
    struct.pack_into("<I", header, 8, len(kernel))
    struct.pack_into("<I", header, 12, len(ramdisk))
    with open(out_path, "wb") as f:
        f.write(header)
        f.write(kernel)
        f.write(b"\x00" * (align(len(kernel)) - len(kernel)))
        f.write(ramdisk)
        f.write(b"\x00" * (align(len(ramdisk)) - len(ramdisk)))
    print(f"boot v3: header_size={hsz} kernel {old_k} -> {len(kernel)} "
          f"ramdisk {old_r} -> {len(ramdisk)}")
    print("wrote", out_path)


if __name__ == "__main__":
    main()
