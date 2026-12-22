#!/usr/bin/env python3
"""Create extra disk images for testing TextOS storage support (Linux only).

Needs: sfdisk, sgdisk, mkfs.fat, mtools (mcopy/mmd), mkntfs, ntfs-3g, exfatprogs
and exfat-fuse (mounting NTFS and exFAT uses FUSE through sudo). Produces in OUTDIR:

  mbr.img    96 MiB, MBR: p1 FAT32 "USBDATA" (48 MiB), p2 NTFS "WINDATA" (rest)
  gpt.img    64 MiB, GPT: p1 FAT32 "GPTVOL" (40 MiB), p2 FAT16 "SMALL" (rest)
  exfat.img  48 MiB, MBR: p1 exFAT "CAMERA" (needs exfatprogs and exfat-fuse)
  hiber.img  32 MiB, MBR: p1 NTFS "HIBER" with a hibernated hiberfil.sys
  blank.img  64 MiB of zeros, for partitioning/formatting tests

usage: mktestdisks.py OUTDIR
"""
import os
import shutil
import subprocess
import sys
import tempfile

MiB = 1024 * 1024


def run(*cmd, **kw):
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, **kw)


def sudo(*cmd):
    run(*(["sudo", "-n"] if os.geteuid() != 0 else []), *cmd)


def blank(path, size):
    with open(path, "wb") as f:
        f.truncate(size)


def splice(disk, part_img, start_lba):
    with open(part_img, "rb") as src, open(disk, "r+b") as dst:
        dst.seek(start_lba * 512)
        shutil.copyfileobj(src, dst)


def fat_files(img, files):
    """files: list of (path, bytes) or (dir_path, None)"""
    for path, data in files:
        if data is None:
            run("mmd", "-i", img, "::" + path)
        else:
            with tempfile.NamedTemporaryFile(delete=False) as t:
                t.write(data)
            run("mcopy", "-i", img, t.name, "::" + path)
            os.unlink(t.name)


def pattern(n):
    return bytes((i * 7 + i // 251) & 0xFF for i in range(n))


def make_mbr(out, work):
    disk = os.path.join(out, "mbr.img")
    blank(disk, 96 * MiB)
    run("sfdisk", "-q", disk, input=b"label: dos\nstart=2048, size=98304, type=c\nstart=100352, type=7\n")
    fat = os.path.join(work, "fat32.img")
    blank(fat, 98304 * 512)
    run("mkfs.fat", "-F", "32", "-s", "1", "-n", "USBDATA", "-h", "2048", fat)
    fat_files(fat, [
        ("/hello.txt", b"Hello from a FAT32 volume!\n"),
        ("/Long File Name.txt", b"long names work\n"),
        ("/photos", None),
        ("/photos/cat.txt", b"meow\n"),
        ("/photos/big.bin", pattern(300 * 1024)),
    ])
    splice(disk, fat, 2048)

    ntfs = os.path.join(work, "ntfs.img")
    nt_sectors = 96 * MiB // 512 - 100352
    blank(ntfs, nt_sectors * 512)
    run("mkntfs", "-F", "-Q", "-q", "-s", "512", "-c", "4096", "-p", "100352", "-L", "WINDATA", ntfs)
    mnt = os.path.join(work, "ntmnt")
    os.makedirs(mnt, exist_ok=True)
    sudo("ntfs-3g", ntfs, mnt)
    try:
        def put(rel, data):
            tmp = os.path.join(work, "tmpfile")
            with open(tmp, "wb") as f:
                f.write(data)
            sudo("cp", tmp, os.path.join(mnt, rel))
        sudo("mkdir", "-p", os.path.join(mnt, "Documents"), os.path.join(mnt, "many"))
        put("readme.txt", b"This file lives on NTFS.\n")
        put("Documents/Report 2026.txt", b"Quarterly report\nLine two\n")
        put("big.bin", pattern(1024 * 1024))
        for i in range(80):                       # enough entries for an index allocation
            put(f"many/file{i:03d}.txt", f"file number {i}\n".encode())
    finally:
        sudo("umount", mnt)
    splice(disk, ntfs, 100352)


def make_gpt(out, work):
    disk = os.path.join(out, "gpt.img")
    blank(disk, 64 * MiB)
    run("sgdisk", "-o", "-n", "1:2048:+40M", "-t", "1:0700", "-n", "2:0:0", "-t", "2:0700", disk)
    # partition 1 at 2048, 81920 sectors; partition 2 starts at 83968
    out_txt = subprocess.run(["sgdisk", "-i", "2", disk], capture_output=True, text=True).stdout
    first = int(out_txt.split("First sector: ")[1].split()[0])
    last = int(out_txt.split("Last sector: ")[1].split()[0])
    fat = os.path.join(work, "gfat32.img")
    blank(fat, 81920 * 512)
    run("mkfs.fat", "-F", "32", "-s", "1", "-n", "GPTVOL", "-h", "2048", fat)
    fat_files(fat, [("/gpt.txt", b"GPT partition 1\n")])
    splice(disk, fat, 2048)
    fat16 = os.path.join(work, "gfat16.img")
    blank(fat16, (last - first + 1) * 512)
    run("mkfs.fat", "-F", "16", "-n", "SMALL", "-h", str(first), fat16)
    fat_files(fat16, [("/small.txt", b"FAT16 on GPT\n")])
    splice(disk, fat16, first)


def make_exfat(out, work):
    disk = os.path.join(out, "exfat.img")
    blank(disk, 48 * MiB)
    run("sfdisk", "-q", disk, input=b"label: dos\nstart=2048, type=7\n")
    part = os.path.join(work, "exfat.img")
    blank(part, 48 * MiB - 2048 * 512)
    run("mkfs.exfat", "-L", "CAMERA", "-c", "4K", part)
    mnt = os.path.join(work, "exmnt")
    os.makedirs(mnt, exist_ok=True)
    loop = subprocess.run((["sudo", "-n"] if os.geteuid() != 0 else []) + ["losetup", "-f", "--show", part],
                          check=True, capture_output=True, text=True).stdout.strip()
    sudo("mount.exfat-fuse", loop, mnt)          # exfat-fuse wants a block device
    try:
        def put(rel, data):
            tmp = os.path.join(work, "tmpfile")
            with open(tmp, "wb") as f:
                f.write(data)
            sudo("cp", tmp, os.path.join(mnt, rel))
        sudo("mkdir", "-p", os.path.join(mnt, "Holiday Photos"), os.path.join(mnt, "deep/a/b"),
             os.path.join(mnt, "lots"))
        put("hello.txt", b"Hello from exFAT!\n")
        put("Holiday Photos/A very long file name for an exFAT volume.txt", b"long names are fine\n")
        put("deep/a/b/c.txt", b"three levels down\n")
        put("caf\u00e9.txt", b"accent\n")
        put("big.bin", pattern(700 * 1024))
        put("video.bin", pattern(1024 * 1024))
        for i in range(60):                      # more than one 4 KiB cluster of entries
            put(f"lots/entry{i:02d}.txt", f"entry {i}\n".encode())
    finally:
        sudo("umount", mnt)
        sudo("losetup", "-d", loop)
    splice(disk, part, 2048)


def make_hiber(out, work):
    disk = os.path.join(out, "hiber.img")
    blank(disk, 32 * MiB)
    run("sfdisk", "-q", disk, input=b"label: dos\nstart=2048, type=7\n")
    part = os.path.join(work, "hiber.img")
    blank(part, 32 * MiB - 2048 * 512)
    run("mkntfs", "-F", "-Q", "-q", "-s", "512", "-c", "4096", "-p", "2048", "-L", "HIBER", part)
    mnt = os.path.join(work, "hbmnt")
    os.makedirs(mnt, exist_ok=True)
    sudo("ntfs-3g", part, mnt)
    try:
        tmp = os.path.join(work, "tmpfile")
        with open(tmp, "wb") as f:
            f.write(b"hibr" + bytes(8188))        # what Windows leaves when it hibernates
        sudo("cp", tmp, os.path.join(mnt, "hiberfil.sys"))
        with open(tmp, "wb") as f:
            f.write(b"left by Windows\n")
        sudo("cp", tmp, os.path.join(mnt, "notes.txt"))
    finally:
        sudo("umount", mnt)
    splice(disk, part, 2048)


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    for tool in ("sfdisk", "sgdisk", "mkfs.fat", "mcopy", "mkntfs", "ntfs-3g", "mkfs.exfat", "mount.exfat-fuse"):
        if not shutil.which(tool):
            sys.exit(f"missing tool: {tool}")
    with tempfile.TemporaryDirectory() as work:
        make_mbr(out, work)
        make_gpt(out, work)
        make_exfat(out, work)
        make_hiber(out, work)
    blank(os.path.join(out, "blank.img"), 64 * MiB)
    print(f"test disks written to {out}")


if __name__ == "__main__":
    main()
