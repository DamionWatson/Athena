#!/usr/bin/env python3
"""Work with the files inside a TextOS disk image from your PC (any OS).

  fsutil.py IMAGE ls [PATH]          list a directory
  fsutil.py IMAGE cat PATH           print a file
  fsutil.py IMAGE get PATH [DEST]    copy a file out of the image
  fsutil.py IMAGE put SRC PATH       copy a file into the image
  fsutil.py IMAGE mkdir PATH         create a directory
  fsutil.py IMAGE rm PATH            delete a file or empty directory
  fsutil.py IMAGE tree               list everything
"""
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fat16 import Fat16, FsError  # noqa: E402


def open_fs(path):
    with open(path, "rb") as f:
        img = bytearray(f.read())
    for i in range(4):
        ptype = img[0x1BE + i * 16 + 4]
        if ptype in (0x04, 0x06, 0x0E):
            lba = struct.unpack_from("<I", img, 0x1BE + i * 16 + 8)[0]
            return img, Fat16(img, lba)
    sys.exit("no FAT16 partition found in the image")


def tree(fs, path="/", indent=""):
    for e in fs.listdir(path):
        print(f"{indent}{e.name}{'/' if e.is_dir else ''}" + ("" if e.is_dir else f"  ({e.size} bytes)"))
        if e.is_dir:
            tree(fs, f"{path.rstrip('/')}/{e.name}", indent + "  ")


def main(argv):
    if len(argv) < 2:
        sys.exit(__doc__)
    image, cmd, args = argv[0], argv[1], argv[2:]
    img, fs = open_fs(image)
    dirty = False
    try:
        if cmd == "ls":
            for e in fs.listdir(args[0] if args else "/"):
                print(f"{e.name:<13}{'<DIR>' if e.is_dir else e.size:>10}")
        elif cmd == "tree":
            tree(fs)
        elif cmd == "cat":
            sys.stdout.buffer.write(fs.read_file(args[0]))
        elif cmd == "get":
            dest = args[1] if len(args) > 1 else os.path.basename(args[0])
            with open(dest, "wb") as f:
                f.write(fs.read_file(args[0]))
        elif cmd == "put":
            with open(args[0], "rb") as f:
                fs.write_file(args[1], f.read())
            dirty = True
        elif cmd == "mkdir":
            fs.makedirs(args[0])
            dirty = True
        elif cmd == "rm":
            fs.remove(args[0])
            dirty = True
        else:
            sys.exit(__doc__)
    except (FsError, IndexError) as e:
        sys.exit(f"error: {e or 'missing argument'}")
    if dirty:
        with open(image, "r+b") as f:
            f.write(img)


if __name__ == "__main__":
    main(sys.argv[1:])
