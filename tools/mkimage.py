#!/usr/bin/env python3
"""Build a bootable TextOS disk image.

Layout (512-byte sectors):
  LBA 0            MBR: boot sector (boot/boot.asm) + partition table
  LBA 1 .. N       kernel flat binary (N <= 896)
  LBA 2048 .. end  FAT16 partition (type 0x06) holding the files from --files

Because the data partition is plain FAT16, the image can be opened with
Windows/Linux tools, or with tools/fsutil.py on any OS.

With --efi, the UEFI loader is also copied to /EFI/BOOT/BOOTX64.EFI on that
partition, so the same image boots on BIOS PCs (through the MBR boot code) and
on UEFI PCs (the firmware looks for that file on removable and fixed disks).
"""
import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fat16 import Fat16, FsError  # noqa: E402

SECTOR = 512
KERNEL_SECTORS_OFFSET = 0x1B0          # must match `kernel_sectors` in boot/boot.asm
PART_TABLE = 0x1BE
PART_START = 2048                      # 1 MiB: room for the kernel area
MAX_KERNEL_SECTORS = (0x80000 - 0x10000) // SECTOR   # low-memory load window
FAT16_TYPE = 0x06


def build(boot: bytes, kernel: bytes, size_mb: int, files_dir: str | None, label: str,
          efi: bytes | None = None) -> bytearray:
    if len(boot) != SECTOR or boot[510:512] != b"\x55\xaa":
        sys.exit("boot sector must be exactly 512 bytes and end with 0x55AA")
    if any(boot[PART_TABLE:510]):
        sys.exit("boot sector code overlaps the partition table")
    kernel_sectors = (len(kernel) + SECTOR - 1) // SECTOR
    if kernel_sectors > MAX_KERNEL_SECTORS:
        sys.exit(f"kernel is {kernel_sectors} sectors, limit is {MAX_KERNEL_SECTORS}")

    total = size_mb * 1024 * 1024 // SECTOR
    part_sectors = total - PART_START
    image = bytearray(total * SECTOR)

    mbr = bytearray(boot)
    struct.pack_into("<H", mbr, KERNEL_SECTORS_OFFSET, kernel_sectors)
    struct.pack_into("<I", mbr, 0x1B8, 0x54584F53)                    # disk signature "SOXT"
    entry = struct.pack("<B3sB3sII", 0x80, b"\xFE\xFF\xFF", FAT16_TYPE, b"\xFE\xFF\xFF",
                        PART_START, part_sectors)
    mbr[PART_TABLE:PART_TABLE + 16] = entry
    image[0:SECTOR] = mbr
    image[SECTOR:SECTOR + len(kernel)] = kernel

    fs = Fat16.format(image, PART_START, part_sectors, label=label)
    if efi:
        fs.mkdir("/EFI")
        fs.mkdir("/EFI/BOOT")
        fs.write_file("/EFI/BOOT/BOOTX64.EFI", efi)
    if files_dir:
        copy_tree(fs, files_dir, "")
    return image, kernel_sectors, fs


def copy_tree(fs: Fat16, src: str, dst: str) -> None:
    for name in sorted(os.listdir(src)):
        path = os.path.join(src, name)
        target = f"{dst}/{name}"
        try:
            if os.path.isdir(path):
                fs.mkdir(target)
                copy_tree(fs, path, target)
            else:
                with open(path, "rb") as f:
                    fs.write_file(target, f.read())
        except FsError as e:
            sys.exit(f"{path}: {e}")


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--boot", required=True, help="boot sector binary (512 bytes)")
    ap.add_argument("--kernel", required=True, help="kernel flat binary")
    ap.add_argument("--efi", help="UEFI loader to store as /EFI/BOOT/BOOTX64.EFI")
    ap.add_argument("--files", help="directory whose contents are copied into the FAT16 partition")
    ap.add_argument("--size", type=int, default=16, help="image size in MiB (default 16)")
    ap.add_argument("--label", default="TEXTOS", help="volume label")
    ap.add_argument("-o", "--output", required=True)
    args = ap.parse_args()

    with open(args.boot, "rb") as f:
        boot = f.read()
    with open(args.kernel, "rb") as f:
        kernel = f.read()
    efi = None
    if args.efi:
        with open(args.efi, "rb") as f:
            efi = f.read()
    image, ks, fs = build(boot, kernel, args.size, args.files, args.label, efi)
    with open(args.output, "wb") as f:
        f.write(image)
    free_kb = fs.free_clusters() * fs.cluster_bytes // 1024
    print(f"{args.output}: {len(image) // 1024} KiB, kernel {len(kernel)} bytes ({ks} sectors), "
          f"FAT16 {fs.clusters} clusters, {free_kb} KiB free")


if __name__ == "__main__":
    main()
