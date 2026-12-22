# TextOS

A small text-based operating system for x86 PCs. One disk image boots on BIOS PCs and on UEFI PCs.

* **Assembly** (NASM): the boot sector, the kernel entry point, interrupt stubs and the real-mode BIOS call thunk.
* **C++** (freestanding C++17, no exceptions/RTTI): the kernel, drivers and all user-facing programs, and the
  64-bit UEFI loader.
* **Python**: build and test tooling. It builds the disk image (and, from milestone 3, formats the
  file system and copies files into it) and boots the OS in QEMU to test it automatically.

## Status: version 1.1, all six milestones done, plus UEFI boot

### How it boots

* **BIOS PCs** (and UEFI PCs in Legacy/CSM mode): the MBR boot sector loads the kernel and switches
  to 32-bit protected mode.
* **UEFI PCs**: the firmware runs `\EFI\BOOT\BOOTX64.EFI` from the FAT16 partition. This 64-bit
  loader (`efi/`) keeps the firmware's graphics mode, copies the TextOS disk into memory, picks a free
  block of RAM for the heap from the UEFI memory map, leaves the firmware, switches the CPU from long
  mode to 32-bit protected mode and starts the same kernel (it is embedded in the loader). There is no
  VGA text mode on UEFI, so the kernel draws its 80x25 text screen on the graphics framebuffer with a
  built-in 8x16 font, scaled up on large screens.
* Secure Boot must be off (the loader is not signed). After a UEFI boot from a USB stick TextOS works
  on the in-memory copy (`rd0`): changes are lost at power-off. IDE and SATA disks are written for real
  either way. The keyboard must be PS/2 or emulated by the firmware's USB legacy support.

The OS boots from a raw disk image, switches to 32-bit protected mode, and runs an interactive shell
with line editing and command history. The boot disk has an MBR partition table: the kernel lives in
the first megabyte and the rest is a FAT16 partition mounted at `/`.

Storage support:

* **Disks:** all four IDE/ATA positions (`hd0`-`hd3`, LBA28/LBA48) and SATA disks on AHCI
  controllers (`sd0`, `sd1`, ...). When the PC boots TextOS from a disk it has no driver for
  (a USB stick), the kernel reads and writes it through the BIOS (`bd0`, INT 13h from a
  real-mode thunk). USB drives plugged in after boot are not supported yet.
* **Partition tables:** MBR (primary and logical partitions) and GPT, read and write.
* **File systems:** FAT12/FAT16/FAT32 read and write (long file names are shown and can be used to
  open files; new files get 8.3 names). exFAT read and write, with long names for new files too
  (USB sticks and SD cards over 32 GB use it). NTFS (Windows) read, and existing files can be
  changed: grown, shrunk or rewritten, with clusters taken from `$Bitmap`. New files, folders,
  deletes and renames on NTFS are refused, as are compressed, encrypted and sparse files.
* **Windows safety:** an NTFS volume is mounted read-only when Windows did not shut it down fully:
  hibernated (`hiberfil.sys` starts with `hibr`), Fast Startup or a crash (`$LogFile` not clean),
  or marked dirty. Boot messages and `df` say why. Turn off Fast Startup in Windows (Control
  Panel > Power Options) and shut down normally to let TextOS change files there.
* **Mounting:** every partition with a file system is mounted at boot as `/mnt/<partition>`, e.g.
  `/mnt/hd1p2`. Files can be copied and moved between volumes.
* **Tools:** `disks`, `parts`, `mklabel`, `mkpart`, `rmpart`, `format` (FAT16/FAT32/exFAT). Destructive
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

Files keep their line endings (LF or CRLF). Files on read-only volumes open, but can only be
saved elsewhere with Ctrl+W. On NTFS an existing file can be saved in place. `view <file>` opens the same screen as a read-only pager
(Space/b page, `/` find, `n` next, `g`/`G` top/bottom, `q` quit). Both also work from a serial
terminal (`make run-serial`).

File explorer: `files [folder]` opens two panes side by side. Tab switches panes; copy and move
go from the active pane to the folder in the other one and work on whole folders. Space marks
several entries. When it closes, the shell continues in the active pane's folder.

| Key | Action | Key | Action |
|-----|--------|-----|--------|
| Enter | Open folder / edit file | Backspace | Parent folder |
| F2 or r | Rename | F3 or v | View |
| F4 or e | Edit | F5 or c | Copy |
| F6 or m | Move | F7 or n | New folder |
| F8, d or Del | Delete (asks) | F9 or f | New file |
| g | Go to a folder | = | Same folder in both panes |
| F1 or ? | Key list | F10, q or Esc | Quit |

Shell: Tab completes command, file and folder names (Tab twice lists the choices).
`command | more` pages output, `command > file` and `command >> file` save it. `more <file>`
pages a file at the prompt. `help <command>` shows the command's page from `/help` on the
disk, and `help topics` lists guides (keys, shell, storage, usb). `cp -r` and `rm -r` work on
folders.

Shell commands (`help` lists them):

| Area    | Commands |
|---------|----------|
| Files   | `ls` `cd` `pwd` `cat` `more` `edit` `view` `files` `write` `append` `touch` `mkdir` `rmdir` `rm` `cp` `mv` `df` |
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
M4 full-screen text editor and pager; M5 two-pane file explorer; M6 Tab completion, `| more`,
redirection, help pages on disk, recursive copy/delete, USB boot through the BIOS; M7 UEFI boot;
1.2 exFAT read/write and format, NTFS writing to existing files.

## Build and run

You need `nasm`, `g++` (able to compile with `-m32`), GNU `ld`/`objcopy`, `make`, `python3`,
`clang` and `lld` (for the UEFI loader) and `qemu-system-i386`. UEFI tests also need
`qemu-system-x86_64` and OVMF.

```sh
# Debian / Ubuntu / WSL
sudo apt install build-essential nasm python3 clang lld qemu-system-x86 ovmf
# only for make test-storage:
sudo apt install mtools dosfstools ntfs-3g gdisk fdisk exfatprogs exfat-fuse

make            # builds build/textos.img
make run        # boots it in a QEMU window (serial output mirrored to this terminal)
                # extra disks: qemu-system-i386 -drive format=raw,file=build/textos.img \
                #   -drive format=raw,file=other.img,index=1
make run-serial # boots headless; use the shell from this terminal
make run-uefi   # boots it with UEFI firmware (OVMF) in QEMU
make test       # automated tests (87 checks: BIOS, USB, UEFI disk and UEFI USB boots)
make test-storage  # + 59 storage checks with extra FAT32/exFAT/NTFS/GPT/AHCI disks (Linux)
```

Files in `rootfs/` are copied into the disk image at build time. To work with files in a built
image from your PC:

```sh
python3 tools/fsutil.py build/textos.img tree
python3 tools/fsutil.py build/textos.img put notes.txt /notes/notes.txt
python3 tools/fsutil.py build/textos.img get /projects/plan.txt
```

On macOS, `brew install nasm qemu x86_64-elf-gcc` and build with `make CXX=x86_64-elf-g++ LD=x86_64-elf-ld OBJCOPY=x86_64-elf-objcopy`.

### Real hardware (USB stick)

1. Write `build/textos.img` to a USB stick as a raw image: Rufus in "DD image" mode or
   balenaEtcher on Windows, `sudo dd if=build/textos.img of=/dev/sdX bs=4M conv=fsync` on Linux.
   This erases the stick.
2. Choose the stick in the boot menu. On a UEFI PC, turn Secure Boot off first. The first line
   says `Booted by UEFI` or `Booted from BIOS drive 0x80`. `help usb` in TextOS has the same steps.

`make test` checks these paths in QEMU: a BIOS boot from an emulated USB stick (SeaBIOS), and UEFI
boots (OVMF) from a SATA disk and from a USB stick.

## Layout

```
boot/boot.asm          MBR boot sector: loads kernel, enables A20, enters protected mode
boot/bios16.asm        real-mode thunk: lets the kernel call BIOS interrupts (INT 13h for USB boot)
efi/loader.cpp         UEFI loader (BOOTX64.EFI): graphics, memory map, disk copy, starts the kernel
efi/trampoline.asm     64-bit long mode -> 32-bit protected mode switch, jump to the kernel
efi/efi.h              the parts of the UEFI specification the loader uses
kernel/boot/           boot info handed over by the UEFI loader
kernel/arch/entry.asm  kernel entry: stack, zero .bss, C++ constructors, kmain()
kernel/arch/isr_stubs.asm  interrupt entry stubs, GDT/IDT loading
kernel/arch/           interrupts.cpp (GDT, IDT, dispatch, panic screen), pic.cpp, bios.cpp (BIOS calls)
kernel/kernel.cpp      kmain: initialise drivers, start the shell
kernel/drivers/        VGA text or framebuffer text (8x16 font), PS/2 keyboard, serial, PIT timer + speaker, RTC, PCI, ATA (IDE), AHCI (SATA),
                       BIOS disk and RAM disk (boot disk without a native driver, e.g. USB)
kernel/block/          block devices, MBR/GPT partition tables
kernel/lib/            string functions, console + printf
kernel/fs/             VFS + mounts, FAT12/16/32, exFAT, NTFS, volume scanning, paths, tree copy/delete
kernel/mm/             kernel heap (new/delete), memory detection
kernel/shell/          shell line editor, Tab completion, pipes/redirection, pager, built-in commands
kernel/ui/             full-screen text UI layer (VGA + ANSI on serial)
kernel/apps/           full-screen programs: editor, file explorer
kernel/linker.ld       kernel loaded at physical 0x10000
rootfs/                files copied into the FAT16 partition (help pages in rootfs/help)
tools/mkimage.py       builds the disk image: MBR + kernel + formatted FAT16 partition + BOOTX64.EFI
tools/fat16.py         FAT16 library (format, read, write) used by the tools and tests
tools/fsutil.py        ls/cat/get/put/mkdir/rm files inside an image from the host
tools/test_os.py       boots in QEMU and drives the shell over serial
tools/mktestdisks.py   builds FAT32/exFAT/NTFS/GPT test disks (Linux) for `make test-storage`
tools/mkupcase.py      generates the exFAT up-case table (kernel/fs/exfat_upcase.cpp)
```

## Memory map

| Address            | Use                                  |
|--------------------|--------------------------------------|
| 0x00F00 – 0x04FFF  | BIOS call buffers (disk packet, 16 KiB transfer buffer) |
| 0x05000 – 0x06FFF  | real-mode stack and register block for BIOS calls |
| 0x07000            | real-mode BIOS call thunk (copied there at boot) |
| 0x07C00            | boot sector                          |
| 0x10000 – 0x7FFFF  | kernel image + .bss (max 448 KiB)    |
| < 0x90000          | kernel stack (grows down)            |
| 0xB8000            | VGA text buffer                      |
| 0x100000 –         | kernel heap (BIOS: memory − 2 MiB, 3–64 MiB; UEFI: biggest free block, up to 64 MiB) |

## Disk layout

| Sectors (LBA)   | Content                                         |
|-----------------|-------------------------------------------------|
| 0               | MBR: boot code, kernel size at 0x1B0, partition table |
| 1 – 2047        | kernel (max 896 sectors used)                   |
| 2048 – end      | FAT16 partition (type 0x06), 2 KiB clusters, holds /EFI/BOOT/BOOTX64.EFI |
