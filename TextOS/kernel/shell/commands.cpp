// Built-in shell commands. Add a command: write a function and add a row to `commands`.
#include "shell.h"
#include "../lib/console.h"
#include "../lib/string.h"
#include "../drivers/vga.h"
#include "../mm/heap.h"
#include "../include/io.h"
#include "../version.h"
#include "../drivers/timer.h"
#include "../drivers/rtc.h"
#include "../fs/vfs.h"
#include "pager.h"

int cmd_ls(int, char**);    int cmd_cd(int, char**);    int cmd_pwd(int, char**);
int cmd_cat(int, char**);   int cmd_mkdir(int, char**); int cmd_rmdir(int, char**);
int cmd_rm(int, char**);    int cmd_cp(int, char**);    int cmd_mv(int, char**);
int cmd_touch(int, char**); int cmd_write(int, char**); int cmd_append(int, char**);
int cmd_df(int, char**);
int cmd_edit(int, char**);  int cmd_view(int, char**);  int cmd_files(int, char**); int cmd_more(int, char**);
int cmd_disks(int, char**); int cmd_parts(int, char**); int cmd_mklabel(int, char**);
int cmd_mkpart(int, char**); int cmd_rmpart(int, char**); int cmd_format(int, char**);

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

int cmd_date(int, char**) {
    rtc::DateTime t = rtc::now();
    console::printf("%04u-%02u-%02u %02u:%02u:%02u (RTC)\n", t.year, t.month, t.day, t.hour, t.minute, t.second);
    return 0;
}

int cmd_uptime(int, char**) {
    uint32_t t = timer::ticks();
    uint32_t secs = t / timer::HZ;
    console::printf("up %u:%02u:%02u (%u ms since boot)\n", secs / 3600, (secs / 60) % 60, secs % 60, t);
    return 0;
}

int cmd_sleep(int argc, char** argv) {
    uint32_t ms;
    if (argc < 2 || !parse_uint(argv[1], &ms)) { console::write("usage: sleep <milliseconds>\n"); return 1; }
    timer::sleep_ms(ms);
    return 0;
}

int cmd_beep(int argc, char** argv) {
    uint32_t freq = 880, ms = 200;
    if (argc > 1 && !parse_uint(argv[1], &freq)) { console::write("usage: beep [hz] [ms]\n"); return 1; }
    if (argc > 2 && !parse_uint(argv[2], &ms)) { console::write("usage: beep [hz] [ms]\n"); return 1; }
    timer::beep(freq, ms);
    return 0;
}

int cmd_crash(int argc, char** argv) {
    if (argc < 2 || strcmp(argv[1], "--yes")) {
        console::write("This halts the system with a CPU exception. Run 'crash --yes' to confirm.\n");
        return 1;
    }
    // Divide by zero -> CPU exception 0 -> panic screen. Done in assembly because
    // the compiler is free to optimise a C++ division by zero away.
    asm volatile("xor %%ecx, %%ecx; mov $1, %%eax; xor %%edx, %%edx; div %%ecx" ::: "eax", "ecx", "edx");
    return 0;
}

int cmd_reboot(int, char**) {
    console::write("Rebooting...\n");
    for (int i = 0; i < 100000 && (inb(0x64) & 0x02); ++i) {}
    outb(0x64, 0xFE);             // pulse CPU reset line via the keyboard controller
    for (int i = 0; i < 1000000; ++i) io_wait();
    outb(0xCF9, 0x02);            // PCs without a keyboard controller: reset control register
    outb(0xCF9, 0x06);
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
    {"help",     "help [command]",     "List commands / show usage", cmd_help},
    {"clear",    "clear",              "Clear the screen",                   cmd_clear},
    {"echo",     "echo [text...]",     "Print text",                         cmd_echo},
    {"ver",      "ver",                "Show OS version",                    cmd_ver},
    {"mem",      "mem",                "Show memory usage",         cmd_mem},
    {"ls",       "ls [path]",          "List a directory",                   cmd_ls},
    {"cd",       "cd [dir]",           "Change directory", cmd_cd},
    {"pwd",      "pwd",                "Show current directory",        cmd_pwd},
    {"cat",      "cat <file>...",      "Show file contents",                 cmd_cat},
    {"edit",     "edit [file]",        "Full-screen text editor",            cmd_edit},
    {"view",     "view <file>",        "Read a file page by page",           cmd_view},
    {"more",     "more <file>",        "Page through a file",                cmd_more},
    {"files",    "files [dir]",        "Two-pane file explorer",             cmd_files},
    {"write",    "write <file> [text]","Write text to a file",  cmd_write},
    {"append",   "append <file> <text>","Add a line to a file",      cmd_append},
    {"touch",    "touch <file>...",    "Create file / update its time", cmd_touch},
    {"mkdir",    "mkdir <dir>...",     "Create directories",                 cmd_mkdir},
    {"rmdir",    "rmdir <dir>...",     "Remove empty directories",           cmd_rmdir},
    {"rm",       "rm [-r] <file>...",  "Delete files (-r: folders too)",     cmd_rm},
    {"cp",       "cp [-r] <src> <dest>", "Copy files (-r: folders too)",     cmd_cp},
    {"mv",       "mv <src> <dest>",    "Move or rename", cmd_mv},
    {"df",       "df",                 "Show disk usage",    cmd_df},
    {"disks",    "disks",              "List disks",                         cmd_disks},
    {"parts",    "parts [disk]",       "List partitions and volumes",        cmd_parts},
    {"mklabel",  "mklabel <disk> mbr|gpt", "New partition table (erases)",   cmd_mklabel},
    {"mkpart",   "mkpart <disk> <size|rest> <type>", "Create a partition",   cmd_mkpart},
    {"rmpart",   "rmpart <partition>", "Delete a partition",                 cmd_rmpart},
    {"format",   "format <part> fat16|fat32|exfat [label]", "Format a partition",  cmd_format},
    {"color",    "color <fg> [bg]",    "Set text colour",                    cmd_color},
    {"history",  "history",            "Show recent commands",               cmd_history},
    {"date",     "date",               "Show date and time",    cmd_date},
    {"uptime",   "uptime",             "Time since boot",                    cmd_uptime},
    {"sleep",    "sleep <ms>",         "Wait some milliseconds",  cmd_sleep},
    {"beep",     "beep [hz] [ms]",     "Play a tone on the speaker",      cmd_beep},
    {"crash",    "crash --yes",        "Test the panic screen",      cmd_crash},
    {"reboot",   "reboot",             "Restart the computer",               cmd_reboot},
    {"shutdown", "shutdown",           "Power off",  cmd_shutdown},
};
const int command_count = sizeof(commands) / sizeof(commands[0]);

} // namespace shell

namespace {
int cmd_help(int argc, char** argv) {
    if (argc > 1) {
        // A help page on disk (/help/<name>.txt) if there is one, else the built-in line.
        const shell::Command* cmd = nullptr;
        for (int i = 0; i < shell::command_count; ++i)
            if (!strcmp(argv[1], shell::commands[i].name)) cmd = &shell::commands[i];
        char page[64];
        ksnprintf(page, sizeof(page), "/help/%.20s.txt", argv[1]);
        char* text = nullptr;
        uint32_t len = 0;
        bool found = strlen(argv[1]) <= 8 && fs::read_file(page, &text, &len) == fs::OK;
        if (!cmd && !found) {
            console::printf("help: no such command or topic '%s' (try 'help topics')\n", argv[1]);
            return 1;
        }
        if (found) {                   // the page starts with the usage line itself
            pager::show(text, len);
            delete[] text;
        } else {
            console::printf("usage: %s\n  %s\n", cmd->usage, cmd->help);
        }
        return 0;
    }
    // Two columns of "name  description" so every command fits on one screen.
    int half = (shell::command_count + 1) / 2;
    for (int i = 0; i < half; ++i) {
        const auto& a = shell::commands[i];
        console::printf(" %-8s %-30.30s", a.name, a.help);
        if (i + half < shell::command_count) {
            const auto& b = shell::commands[i + half];
            console::printf(" %-8s %.29s", b.name, b.help);
        }
        console::putc('\n');
    }
    console::write("\n'help <command>' for details, 'help topics' for guides. Tab completes names.\n");
    return 0;
}
}
