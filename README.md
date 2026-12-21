# TextOS

A small text-based operating system for x86 PCs.

* **Assembly** (NASM): the boot sector and the kernel entry point.
* **C++** (freestanding C++17, no exceptions/RTTI): the kernel, drivers and all user-facing programs.
* **Python**: build and test tooling. It builds the disk image (and, from milestone 3, formats the
  file system and copies files into it) and boots the OS in QEMU to test it automatically.

## Status: milestone 4 (text editor)

The OS boots from a raw disk image, switches to 32-bit protected mode, and runs an interactive shell
with line editing and command history. The boot disk has an MBR partition table: the kernel lives in
the first megabyte and the rest is a FAT16 partition mounted at `/`.

Storage support:

* **Disks:** all four IDE/ATA positions (`hd0`-`hd3`, LBA28/LBA48) and SATA disks on AHCI
  controllers (`sd0`, `sd1`, ...). USB drives are not supported yet.
* **Partition tables:** MBR (primary and logical partitions) and GPT, read and write.
* **File systems:** FAT12/FAT16/FAT32 read and write (long file names are shown and can be used to
  open files; new files get 8.3 names), NTFS read-only (compressed/encrypted files excepted).
* **Mounting:** every partition with a file system is mounted at boot as `/mnt/<partition>`, e.g.
  `/mnt/hd1p2`. Files can be copied and moved between volumes.
* **Tools:** `disks`, `parts`, `mklabel`, `mkpart`, `rmpart`, `format` (FAT16/FAT32). Destructive
  commands ask you to type `yes`, and the disk TextOS booted from is never modified by them.

Text editor: `edit [file]` opens a full-screen editor with line numbers, auto-indent, tab
display, horizontal scrolling for long lines, and these keys:

| Key | Action | Key | Action |
|-----|--------|-----|--------|
| Ctrl+S | Save | Ctrl+X | Exit (asks to save changes) |
| Ctrl+W | Save as | Ctrl+O | Open another file |
| Ctrl+F | Find (case-insensitive) | Ctrl+N / F3 | Find next |
| Ctrl+G | Go to line | Ctrl+K / Ctrl+U | Cut line(s) / paste |
| Ctrl+A / Home | Start of line | Ctrl+E / End | End of line |

Files keep their line endings (LF or CRLF). Files on read-only volumes (NTFS) open, but can
only be saved elsewhere with Ctrl+W. `view <file>` opens the same screen as a read-only pager
(Space/b page, `/` find, `n` next, `g`/`G` top/bottom, `q` quit). Both also work from a serial
terminal (`make run-serial`).

Shell commands (`help` lists them, `help <command>` shows usage):

| Area    | Commands |
|---------|----------|
| Files   | `ls` `cd` `pwd` `cat` `edit` `view` `write` `append` `touch` `mkdir` `rmdir` `rm` `cp` `mv` `df` |
| Storage | `disks` `parts` `mklabel` `mkpart` `rmpart` `format` |
| System  | `help` `clear` `echo` `ver` `mem` `color` `history` `date` `uptime` `sleep` `beep` `crash` `reboot` `shutdown` |

Example: prepare a second disk

```
textos:/> mklabel hd1 gpt
textos:/> mkpart hd1 2G fat32
textos:/> format hd1p1 fat32 BACKUP
textos:/> cp /docs/about.txt /mnt/hd1p1
```

Milestone history: M1 bootloader + kernel + shell; M2 interrupts (IDT, PIC), PIT timer, IRQ
keyboard, panic screen; M3 ATA disk driver, FAT16 driver, file commands, Python FAT16 tooling;
storage upgrade: multiple disks, AHCI, MBR/GPT, FAT32, NTFS (read), partitioning and formatting;
M4 full-screen text editor and pager.

## Build and run

You need `nasm`, `g++` (able to compile with `-m32`), GNU `ld`/`objcopy`, `make`, `python3`
and `qemu-system-i386`.

```sh
# Debian / Ubuntu / WSL
sudo apt install build-essential nasm python3 qemu-system-x86
# only for make test-storage:
sudo apt install mtools dosfstools ntfs-3g gdisk fdisk

make            # builds build/textos.img
make run        # boots it in a QEMU window (serial output mirrored to this terminal)
                # extra disks: qemu-system-i386 -drive format=raw,file=build/textos.img \
                #   -drive format=raw,file=other.img,index=1
make run-serial # boots headless; use the shell from this terminal
make test       # automated boot test (44 checks)
make test-storage  # + 31 storage checks with extra FAT32/NTFS/GPT/AHCI disks (Linux)
```

Files in `rootfs/` are copied into the disk image at build time. To work with files in a built
image from your PC:

```sh
python3 tools/fsutil.py build/textos.img tree
python3 tools/fsutil.py build/textos.img put notes.txt /notes/notes.txt
python3 tools/fsutil.py build/textos.img get /projects/plan.txt
```

On macOS, `brew install nasm qemu x86_64-elf-gcc` and build with `make CXX=x86_64-elf-g++ LD=x86_64-elf-ld OBJCOPY=x86_64-elf-objcopy`.

To try it on real hardware, write `build/textos.img` to a USB stick (e.g. `dd`) and boot it in
legacy BIOS/CSM mode. UEFI-only machines are not supported.

## Layout

```
boot/boot.asm          MBR boot sector: loads kernel, enables A20, enters protected mode
kernel/arch/entry.asm  kernel entry: stack, zero .bss, C++ constructors, kmain()
kernel/arch/isr_stubs.asm  interrupt entry stubs, GDT/IDT loading
kernel/arch/           interrupts.cpp (GDT, IDT, dispatch, panic screen), pic.cpp
kernel/kernel.cpp      kmain: initialise drivers, start the shell
kernel/drivers/        VGA text, PS/2 keyboard, serial, PIT timer + speaker, RTC, PCI, ATA (IDE), AHCI (SATA)
kernel/block/          block devices, MBR/GPT partition tables
kernel/lib/            string functions, console + printf
kernel/fs/             VFS + mounts, FAT12/16/32, NTFS (read-only), volume scanning, paths
kernel/mm/             kernel heap (new/delete), memory detection
kernel/shell/          shell line editor and built-in commands
kernel/ui/             full-screen text UI layer (VGA + ANSI on serial)
kernel/apps/           full-screen programs: editor
kernel/linker.ld       kernel loaded at physical 0x10000
rootfs/                files copied into the FAT16 partition
tools/mkimage.py       builds the disk image: MBR + kernel + formatted FAT16 partition
tools/fat16.py         FAT16 library (format, read, write) used by the tools and tests
tools/fsutil.py        ls/cat/get/put/mkdir/rm files inside an image from the host
tools/test_os.py       boots in QEMU and drives the shell over serial
tools/mktestdisks.py   builds FAT32/NTFS/GPT test disks (Linux) for `make test-storage`
```

## Memory map

| Address            | Use                                  |
|--------------------|--------------------------------------|
| 0x07C00            | boot sector                          |
| 0x10000 – 0x7FFFF  | kernel image + .bss (max 448 KiB)    |
| < 0x90000          | kernel stack (grows down)            |
| 0xB8000            | VGA text buffer                      |
| 0x100000 –         | kernel heap (memory − 2 MiB, 3–64 MiB) |

## Disk layout

| Sectors (LBA)   | Content                                         |
|-----------------|-------------------------------------------------|
| 0               | MBR: boot code, kernel size at 0x1B0, partition table |
| 1 – 2047        | kernel (max 896 sectors used)                   |
| 2048 – end      | FAT16 partition (type 0x06), 2 KiB clusters     |
