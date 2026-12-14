# TextOS

A small text-based operating system for x86 PCs.

* **Assembly** (NASM): the boot sector and the kernel entry point.
* **C++** (freestanding C++17, no exceptions/RTTI): the kernel, drivers and all user-facing programs.
* **Python**: build and test tooling. It builds the disk image (and, from milestone 3, formats the
  file system and copies files into it) and boots the OS in QEMU to test it automatically.

## Status: milestone 1 (boot + kernel + shell)

The OS boots from a raw disk image, switches to 32-bit protected mode, and runs an interactive shell
with line editing, command history and these commands: `help`, `clear`, `echo`, `ver`, `mem`,
`color`, `history`, `date`, `reboot`, `shutdown`.

## Build and run

You need `nasm`, `g++` (able to compile with `-m32`), GNU `ld`/`objcopy`, `make`, `python3`
and `qemu-system-i386`.

```sh
# Debian / Ubuntu / WSL
sudo apt install build-essential nasm python3 qemu-system-x86

make            # builds build/textos.img
make run        # boots it in a QEMU window (serial output mirrored to this terminal)
make run-serial # boots headless; use the shell from this terminal
make test       # automated boot test (12 checks)
```

On macOS, `brew install nasm qemu x86_64-elf-gcc` and build with `make CXX=x86_64-elf-g++ LD=x86_64-elf-ld OBJCOPY=x86_64-elf-objcopy`.

To try it on real hardware, write `build/textos.img` to a USB stick (e.g. `dd`) and boot it in
legacy BIOS/CSM mode. UEFI-only machines are not supported.

## Layout

```
boot/boot.asm          MBR boot sector: loads kernel, enables A20, enters protected mode
kernel/arch/entry.asm  kernel entry: stack, zero .bss, C++ constructors, kmain()
kernel/kernel.cpp      kmain: initialise drivers, start the shell
kernel/drivers/        VGA text mode, PS/2 keyboard, COM1 serial
kernel/lib/            string functions, console + printf
kernel/mm/             kernel heap (new/delete), memory detection
kernel/shell/          shell line editor and built-in commands
kernel/linker.ld       kernel loaded at physical 0x10000
tools/mkimage.py       builds the bootable disk image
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
