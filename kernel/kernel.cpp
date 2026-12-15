#include <stdint.h>
#include "lib/console.h"
#include "drivers/vga.h"
#include "drivers/serial.h"
#include "drivers/keyboard.h"
#include "drivers/timer.h"
#include "arch/interrupts.h"
#include "mm/heap.h"
#include "shell/shell.h"
#include "fs/fat16.h"
#include "drivers/ata.h"
#include "version.h"

extern "C" char __kernel_end[];

namespace {
constexpr uintptr_t HEAP_START = 0x100000;        // 1 MiB
constexpr size_t    HEAP_SIZE  = 3 * 1024 * 1024; // 3 MiB

void banner(uint32_t boot_drive) {
    console::set_color(vga::WHITE, vga::BLUE);
    console::printf(" %s %s - a small text-based operating system", OS_NAME, OS_VERSION);
    while (console::cursor_x() != 0) console::putc(' ');   // fill the title bar
    console::set_color(vga::LIGHT_GREY, vga::BLACK);
    console::printf("Booted from BIOS drive 0x%02x. Kernel ends at %p. Memory: %u KiB.\n",
                    boot_drive, reinterpret_cast<uint32_t>(__kernel_end), detect_memory_kb());
    fs::Info info;
    if (fs::mounted() && fs::info(&info) == fs::OK)
        console::printf("Disk: %s. FAT16 volume %s mounted, %u KiB free.\n", ata::model(), info.label,
                        info.free_clusters * (info.cluster_bytes / 1024));
    else if (ata::present())
        console::printf("Disk: %s, but no FAT16 partition was found. File commands are unavailable.\n", ata::model());
    else
        console::write("No ATA disk found. File commands are unavailable.\n");
    console::write("Type 'help' for a list of commands.\n\n");
}
}

extern "C" void kmain(uint32_t boot_drive) {
    serial::init();
    console::init();
    interrupts::init();               // GDT, IDT, CPU exception handlers, PIC
    heap::init(HEAP_START, HEAP_SIZE);
    timer::init();                    // IRQ0, 1000 Hz
    keyboard::init();                 // IRQ1
    interrupts::enable();
    fs::mount();                      // ATA disk -> MBR -> FAT16 partition
    banner(boot_drive);
    shell::run();
}
