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
#include "block/blockdev.h"
#include "version.h"

extern "C" char __kernel_end[];

namespace {
constexpr uintptr_t HEAP_START = 0x100000;        // 1 MiB
constexpr size_t    HEAP_MIN   = 3 * 1024 * 1024; // 3 MiB
constexpr size_t    HEAP_MAX   = 64 * 1024 * 1024;

// Heap: from 1 MiB up to (memory - 1 MiB), between 3 and 64 MiB.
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
    console::printf("Booted from BIOS drive 0x%02x. Kernel ends at %p. Memory: %u KiB.\n",
                    boot_drive, reinterpret_cast<uint32_t>(__kernel_end), detect_memory_kb());
    for (int i = 0; i < blockdev::count(); ++i) {
        BlockDevice* d = blockdev::get(i);
        console::printf("Disk %s: %s, %u MiB\n", d->name, d->model, d->sectors / 2048);
    }
    for (int i = 0; i < fs::mount_count(); ++i) {
        const fs::Mount* m = fs::mount_at(i);
        fs::Info info;
        if (m->fs->info(&info) != fs::OK) continue;
        console::printf("  %s volume on %s mounted at %s%s%s\n", info.type, m->dev->name,
                        m->name[0] ? "/mnt/" : "/", m->name, info.read_only ? " (read-only)" : "");
    }
    if (!fs::mounted()) console::write("No boot volume found. File commands are unavailable.\n");
    console::write("Type 'help' for a list of commands.\n\n");
}
}

extern "C" void kmain(uint32_t boot_drive) {
    serial::init();
    console::init();
    bios::init();                     // real-mode BIOS calls (before the PIC is remapped)
    interrupts::init();               // GDT, IDT, CPU exception handlers, PIC
    heap::init(HEAP_START, heap_size());
    timer::init();                    // IRQ0, 1000 Hz
    keyboard::init();                 // IRQ1
    interrupts::enable();
    ata::init();                      // IDE disks -> hd0..hd3
    ahci::init();                     // SATA disks -> sd0, sd1, ...
    if (!volumes::boot_disk_present())    // booted from a disk we have no driver for (USB):
        biosdisk::init(static_cast<uint8_t>(boot_drive));   // use the BIOS -> bd0
    volumes::init();                  // partitions -> file systems -> mounts
    banner(boot_drive);
    shell::run();
}
