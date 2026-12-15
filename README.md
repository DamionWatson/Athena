# TextOS

A small text-based operating system for x86 PCs.

* **Assembly** (NASM): the boot sector and the kernel entry point.
* **C++** (freestanding C++17, no exceptions/RTTI): the kernel, drivers and all user-facing programs.
* **Python**: build and test tooling. It builds the disk image (and, from milestone 3, formats the
  file system and copies files into it) and boots the OS in QEMU to test it automatically.

## Status: milestone 3 (disk + FAT16 file system)

The OS boots from a raw disk image, switches to 32-bit protected mode, and runs an interactive shell
with line editing and command history. The disk has an MBR partition table: the kernel lives in the
first megabyte and the rest is a FAT16 partition, so the image can also be opened on Windows/Linux
(or with `tools/fsutil.py` on any OS).

Shell commands (`help` lists them, `help <command>` shows usage):

| Area   | Commands |
|--------|----------|
| Files  | `ls` `cd` `pwd` `cat` `write` `append` `touch` `mkdir` `rmdir` `rm` `cp` `mv` `df` |
| System | `help` `clear` `echo` `ver` `mem` `color` `history` `date` `uptime` `sleep` `beep` `crash` `reboot` `shutdown` |

File names follow the FAT 8.3 rule (up to 8 characters, a dot, up to 3 characters of extension)
and are case-insensitive. Files created on Windows/Linux with long names show up by their short
name (e.g. `mylong~1.txt`).

Milestone history: M1 bootloader + kernel + shell; M2 interrupts (IDT, PIC), PIT timer, IRQ
keyboard, panic screen; M3 ATA disk driver, FAT16 driver, file commands, Python FAT16 tooling.

## Build and run

You need `nasm`, `g++` (able to compile with `-m32`), GNU `ld`/`objcopy`, `make`, `python3`
and `qemu-system-i386`.

```sh
# Debian / Ubuntu / WSL
sudo apt install build-essential nasm python3 qemu-system-x86

make            # builds build/textos.img
make run        # boots it in a QEMU window (serial output mirrored to this terminal)
make run-serial # boots headless; use the shell from this terminal
make test       # automated boot test (36 checks)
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
kernel/drivers/        VGA text, PS/2 keyboard (IRQ1), COM1 serial, PIT timer + speaker, ATA PIO disk, RTC
kernel/lib/            string functions, console + printf
kernel/fs/             FAT16 driver, path handling
kernel/mm/             kernel heap (new/delete), memory detection
kernel/shell/          shell line editor and built-in commands
kernel/linker.ld       kernel loaded at physical 0x10000
rootfs/                files copied into the FAT16 partition
tools/mkimage.py       builds the disk image: MBR + kernel + formatted FAT16 partition
tools/fat16.py         FAT16 library (format, read, write) used by the tools and tests
tools/fsutil.py        ls/cat/get/put/mkdir/rm files inside an image from the host
tools/test_os.py       boots in QEMU and drives the shell over serial
```

## Memory map

| Address            | Use                                  |
|--------------------|--------------------------------------|
| 0x07C00            | boot sector                          |
| 0x10000 – 0x7FFFF  | kernel image + .bss (max 448 KiB)    |
| < 0x90000          | kernel stack (grows down)            |
| 0xB8000            | VGA text buffer                      |
| 0x100000 – 0x3FFFFF| kernel heap (3 MiB)                  |

## Disk layout

| Sectors (LBA)   | Content                                         |
|-----------------|-------------------------------------------------|
| 0               | MBR: boot code, kernel size at 0x1B0, partition table |
| 1 – 2047        | kernel (max 896 sectors used)                   |
| 2048 – end      | FAT16 partition (type 0x06), 2 KiB clusters     |
