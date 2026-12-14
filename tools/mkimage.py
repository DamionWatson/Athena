#!/usr/bin/env python3
"""Build a bootable TextOS disk image.

Layout (512-byte sectors):
  LBA 0            boot sector (boot/boot.asm), with the kernel size patched in
  LBA 1 .. N       kernel flat binary
  rest             zero padding up to --size (the file system will live here
                   from milestone 3 on; this tool will format it)
"""
import argparse
import struct
import sys

SECTOR = 512
KERNEL_SECTORS_OFFSET = 0x1FC   # must match `kernel_sectors` in boot/boot.asm
MAX_KERNEL_SECTORS = (0x80000 - 0x10000) // SECTOR   # low-memory load window


def build(boot: bytes, kernel: bytes, size_mb: int) -> bytes:
    if len(boot) != SECTOR or boot[510:512] != b"\x55\xaa":
        sys.exit("boot sector must be exactly 512 bytes and end with 0x55AA")
    kernel_sectors = (len(kernel) + SECTOR - 1) // SECTOR
    if kernel_sectors > MAX_KERNEL_SECTORS:
        sys.exit(f"kernel is {kernel_sectors} sectors, limit is {MAX_KERNEL_SECTORS}")

    mbr = bytearray(boot)
    struct.pack_into("<H", mbr, KERNEL_SECTORS_OFFSET, kernel_sectors)

    image = bytearray(mbr)
    image += kernel.ljust(kernel_sectors * SECTOR, b"\0")
    total = size_mb * 1024 * 1024
    if len(image) > total:
        sys.exit("image size too small for boot sector + kernel")
    image += bytes(total - len(image))
    return bytes(image), kernel_sectors


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--boot", required=True, help="boot sector binary (512 bytes)")
    ap.add_argument("--kernel", required=True, help="kernel flat binary")
    ap.add_argument("--size", type=int, default=4, help="image size in MiB (default 4)")
    ap.add_argument("-o", "--output", required=True)
    args = ap.parse_args()

    with open(args.boot, "rb") as f:
        boot = f.read()
    with open(args.kernel, "rb") as f:
        kernel = f.read()
    image, ks = build(boot, kernel, args.size)
    with open(args.output, "wb") as f:
        f.write(image)
    print(f"{args.output}: {len(image) // 1024} KiB, kernel {len(kernel)} bytes ({ks} sectors)")


if __name__ == "__main__":
    main()
