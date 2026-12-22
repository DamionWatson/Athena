#include <stdint.h>
#include "lib/console.h"
#include "drivers/vga.h"
#include "drivers/serial.h"
#include "drivers/keyboard.h"
#include "drivers/timer.h"
#include "arch/interrupts.h"
#include "mm/heap.h"
#include "shell/shell.h"
#include "fs/vfs.h"
#include "fs/volumes.h"
#include "drivers/ata.h"
#include "drivers/ahci.h"
#include "drivers/biosdisk.h"
#include "arch/bios.h"
#include "drivers/ramdisk.h"
#include "boot/boot.h"
#include "block/blockdev.h"
#include "version.h"

extern "C" char __kernel_end[];

namespace {
constexpr uintptr_t HEAP_START = 0x100000;        // 1 MiB
constexpr size_t    HEAP_MIN   = 3 * 1024 * 1024; // 3 MiB
constexpr size_t    HEAP_MAX   = 64 * 1024 * 1024;

// Heap (BIOS boot): from 1 MiB up to (memory - 1 MiB), between 3 and 64 MiB.
// After a UEFI boot the loader picks a free block from the firmware's memory map.
size_t heap_size() {
    size_t avail = (static_cast<size_t>(detect_memory_kb()) - 2048) * 1024;
    if (avail < HEAP_MIN) return HEAP_MIN;
    return avail > HEAP_MAX ? HEAP_MAX : avail;
}

void banner(uint32_t boot_drive) {
    console::set_color(vga::WHITE, vga::BLUE);
    console::printf(" %s %s - a small text-based operating system", OS_NAME, OS_VERSION);
    while (console::cursor_x() != 0) console::putc(' ');   // fill the title bar
    console::set_color(vga::LIGHT_GREY, vga::BLACK);
    if (boot::uefi()) {
        const BootInfo* bi = boot::info();
        console::printf("Booted by UEFI. Screen: %ux%u framebuffer (text x%d). Memory: %u KiB.\n",
                        bi->fb_width, bi->fb_height, vga::scale(), detect_memory_kb());
    } else {
        console::printf("Booted from BIOS drive 0x%02x. Kernel ends at %p. Memory: %u KiB.\n",
                        boot_drive, reinterpret_cast<uint32_t>(__kernel_end), detect_memory_kb());
    }
    for (int i = 0; i < blockdev::count(); ++i) {
        BlockDevice* d = blockdev::get(i);
        console::printf("Disk %s: %s, %u MiB\n", d->name, d->model, d->sectors / 2048);
    }
    for (int i = 0; i < fs::mount_count(); ++i) {
        const fs::Mount* m = fs::mount_at(i);
        fs::Info info;
        if (m->fs->info(&info) != fs::OK) continue;
        console::printf("  %s volume on %s mounted at %s%s", info.type, m->dev->name, m->name[0] ? "/mnt/" : "/", m->name);
        if (info.read_only) console::printf(info.note ? " (read-only: %s)" : " (read-only)", info.note);
        else if (info.note) console::printf(" (%s)", info.note);
        console::putc('\n');
    }
    if (!fs::mounted()) console::write("No boot volume found. File commands are unavailable.\n");
    console::write("Type 'help' for a list of commands.\n\n");
}
}

extern "C" void kmain(uint32_t boot_drive, uint32_t magic, uint32_t info) {
    boot::init(magic, info);          // UEFI loader's boot info, if that is how we started
    const BootInfo* bi = boot::info();
    if (bi && bi->fb_base)            // no VGA text mode under UEFI: draw text on the framebuffer
        vga::use_framebuffer(bi->fb_base, bi->fb_width, bi->fb_height, bi->fb_pitch, bi->fb_format);
    serial::init();
    console::init();
    if (!bi) bios::init();            // real-mode BIOS calls (before the PIC is remapped)
    interrupts::init();               // GDT, IDT, CPU exception handlers, PIC
    if (bi) heap::init(bi->heap_base, bi->heap_size > HEAP_MAX ? HEAP_MAX : bi->heap_size);
    else heap::init(HEAP_START, heap_size());
    timer::init();                    // IRQ0, 1000 Hz
    keyboard::init();                 // IRQ1
    interrupts::enable();
    ata::init();                      // IDE disks -> hd0..hd3
    ahci::init();                     // SATA disks -> sd0, sd1, ...
    if (!volumes::boot_disk_present()) {  // booted from a disk we have no driver for (USB):
        if (bi) ramdisk::init(bi->ramdisk_base, bi->ramdisk_size);   // UEFI: loader's copy -> rd0
        else biosdisk::init(static_cast<uint8_t>(boot_drive));      // BIOS: INT 13h -> bd0
    }
    volumes::init();                  // partitions -> file systems -> mounts
    banner(boot_drive);
    shell::run();
}
