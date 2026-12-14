// Built-in shell commands. Add a command: write a function and add a row to `commands`.
#include "shell.h"
#include "../lib/console.h"
#include "../lib/string.h"
#include "../drivers/vga.h"
#include "../mm/heap.h"
#include "../include/io.h"
#include "../version.h"

namespace shell {
int history_count();
const char* history_entry(int i);
}

namespace {

int cmd_help(int argc, char** argv);

int cmd_clear(int, char**) { console::clear(); return 0; }

int cmd_echo(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) console::printf(i > 1 ? " %s" : "%s", argv[i]);
    console::putc('\n');
    return 0;
}

int cmd_ver(int, char**) {
    console::printf("%s %s (%s)\n", OS_NAME, OS_VERSION, OS_MILESTONE);
    console::write("32-bit protected mode kernel in C++ with an assembly bootloader.\n");
    return 0;
}

int cmd_mem(int, char**) {
    uint32_t kb = detect_memory_kb();
    console::printf("Physical memory : %u KiB (%u MiB)\n", kb, kb / 1024);
    console::printf("Kernel heap     : %u KiB used of %u KiB (%u free blocks)\n",
                    static_cast<uint32_t>(heap::used() / 1024),
                    static_cast<uint32_t>(heap::total() / 1024),
                    static_cast<uint32_t>(heap::free_blocks()));
    return 0;
}

const char* const color_names[16] = {
    "black", "blue", "green", "cyan", "red", "magenta", "brown", "grey",
    "darkgrey", "lightblue", "lightgreen", "lightcyan", "lightred", "pink", "yellow", "white",
};

int color_from_name(const char* s) {
    for (int i = 0; i < 16; ++i) if (!strcmp(s, color_names[i])) return i;
    uint32_t v;
    if (parse_uint(s, &v) && v < 16) return static_cast<int>(v);
    return -1;
}

int cmd_color(int argc, char** argv) {
    if (argc < 2) {
        console::write("Colours: ");
        for (int i = 0; i < 16; ++i) console::printf("%s%s", color_names[i], i < 15 ? ", " : "\n");
        return 1;
    }
    int fg = color_from_name(argv[1]);
    int bg = argc > 2 ? color_from_name(argv[2]) : vga::BLACK;
    if (fg < 0 || bg < 0) { console::write("color: unknown colour\n"); return 1; }
    console::set_color(static_cast<uint8_t>(fg), static_cast<uint8_t>(bg));
    return 0;
}

int cmd_history(int, char**) {
    int n = shell::history_count();
    int first = n > 16 ? n - 16 : 0;
    for (int i = first; i < n; ++i) console::printf("%3d  %s\n", i + 1, shell::history_entry(i));
    return 0;
}

uint8_t cmos(uint8_t reg) { outb(0x70, reg); return inb(0x71); }
uint8_t bcd(uint8_t v, bool binary) { return binary ? v : static_cast<uint8_t>((v & 0x0F) + (v >> 4) * 10); }

int cmd_date(int, char**) {
    while (cmos(0x0A) & 0x80) {}   // wait while RTC update in progress
    bool binary = cmos(0x0B) & 0x04;
    uint8_t s = bcd(cmos(0x00), binary), m = bcd(cmos(0x02), binary), h = bcd(cmos(0x04), binary);
    uint8_t d = bcd(cmos(0x07), binary), mo = bcd(cmos(0x08), binary), y = bcd(cmos(0x09), binary);
    console::printf("20%02u-%02u-%02u %02u:%02u:%02u (RTC)\n", y, mo, d, h, m, s);
    return 0;
}

int cmd_reboot(int, char**) {
    console::write("Rebooting...\n");
    while (inb(0x64) & 0x02) {}
    outb(0x64, 0xFE);             // pulse CPU reset line via the keyboard controller
    for (;;) cpu_halt();
}

int cmd_shutdown(int, char**) {
    console::write("Shutting down...\n");
    outw(0x604, 0x2000);          // QEMU (q35/piix4 ACPI)
    outw(0xB004, 0x2000);         // older QEMU / Bochs
    outw(0x4004, 0x3400);         // VirtualBox
    console::write("It is now safe to turn off your computer.\n");
    asm volatile("cli");
    for (;;) cpu_halt();
}

} // namespace

namespace shell {

extern const Command commands[];
extern const int command_count;
const Command commands[] = {
    {"help",     "help [command]",     "List commands or show help for one", cmd_help},
    {"clear",    "clear",              "Clear the screen",                   cmd_clear},
    {"echo",     "echo [text...]",     "Print text",                         cmd_echo},
    {"ver",      "ver",                "Show OS version",                    cmd_ver},
    {"mem",      "mem",                "Show memory and heap usage",         cmd_mem},
    {"color",    "color <fg> [bg]",    "Set text colour",                    cmd_color},
    {"history",  "history",            "Show recent commands",               cmd_history},
    {"date",     "date",               "Show date and time from the RTC",    cmd_date},
    {"reboot",   "reboot",             "Restart the computer",               cmd_reboot},
    {"shutdown", "shutdown",           "Power off (QEMU/Bochs/VirtualBox)",  cmd_shutdown},
};
const int command_count = sizeof(commands) / sizeof(commands[0]);

} // namespace shell

namespace {
int cmd_help(int argc, char** argv) {
    for (int i = 0; i < shell::command_count; ++i) {
        const auto& c = shell::commands[i];
        if (argc > 1) {
            if (!strcmp(argv[1], c.name)) { console::printf("usage: %s\n  %s\n", c.usage, c.help); return 0; }
            continue;
        }
        console::printf("  %-18s %s\n", c.usage, c.help);
    }
    if (argc > 1) { console::printf("help: no such command '%s'\n", argv[1]); return 1; }
    console::write("Keys: Up/Down = history, Ctrl+C = cancel line, Ctrl+L = clear screen\n");
    return 0;
}
}
