#include "shell.h"
#include "../lib/console.h"
#include "../lib/string.h"
#include "../drivers/keyboard.h"
#include "../drivers/vga.h"
#include "../fs/path.h"

namespace shell {
extern const Command commands[];
extern const int command_count;
}

namespace {

constexpr int HISTORY = 16;
char history[HISTORY][shell::MAX_LINE];
int history_len = 0;
char current_dir[path::MAX] = "/";

void prompt() {
    uint8_t saved = console::color();
    console::set_color(vga::LIGHT_GREEN, vga::BLACK);
    console::write("textos");
    console::set_color(vga::LIGHT_GREY, vga::BLACK);
    console::write(":");
    console::set_color(vga::LIGHT_CYAN, vga::BLACK);
    console::write(current_dir);
    console::set_color(vga::LIGHT_GREY, vga::BLACK);
    console::write("> ");
    console::set_color(saved & 0x0F, saved >> 4);
}

void add_history(const char* line) {
    if (!*line) return;
    if (history_len && !strcmp(history[(history_len - 1) % HISTORY], line)) return;
    strncpy(history[history_len % HISTORY], line, shell::MAX_LINE - 1);
    history[history_len % HISTORY][shell::MAX_LINE - 1] = 0;
    ++history_len;
}

void erase_line(int len) { while (len--) console::putc('\b'); }

// Read one line with backspace, history (up/down), Ctrl+C and Ctrl+L.
void read_line(char* buf) {
    int len = 0;
    int hist_pos = history_len;   // == history_len means "editing a new line"
    buf[0] = 0;
    for (;;) {
        int k = input::wait_key();
        if (k == KEY_ENTER) { console::putc('\n'); buf[len] = 0; return; }
        if (k == KEY_BACKSPACE) {
            if (len) { --len; console::putc('\b'); }
        } else if (k == KEY_CTRL('c')) {
            console::write("^C\n"); len = 0; buf[0] = 0; return;
        } else if (k == KEY_CTRL('l')) {
            console::clear(); prompt(); buf[len] = 0; console::write(buf);
        } else if (k == KEY_UP || k == KEY_DOWN) {
            int oldest = history_len > HISTORY ? history_len - HISTORY : 0;
            int next = hist_pos + (k == KEY_UP ? -1 : 1);
            if (next < oldest || next > history_len) continue;
            hist_pos = next;
            erase_line(len);
            if (hist_pos == history_len) { len = 0; buf[0] = 0; }
            else { strcpy(buf, history[hist_pos % HISTORY]); len = static_cast<int>(strlen(buf)); }
            console::write(buf);
        } else if (k >= 32 && k < 127 && len < shell::MAX_LINE - 1) {
            buf[len++] = static_cast<char>(k);
            console::putc(static_cast<char>(k));
        }
    }
}

// Split a line into arguments in place. Supports "double" and 'single' quoted strings.
int tokenize(char* line, char** argv) {
    int argc = 0;
    char* p = line;
    while (*p && argc < shell::MAX_ARGS) {
        while (*p == ' ' || *p == '\t') ++p;
        if (!*p) break;
        if (*p == '"' || *p == '\'') {
            char quote = *p;
            argv[argc++] = ++p;
            while (*p && *p != quote) ++p;
        } else {
            argv[argc++] = p;
            while (*p && *p != ' ' && *p != '\t') ++p;
        }
        if (*p) *p++ = 0;
    }
    return argc;
}

} // namespace

namespace shell {

int execute(char* line) {
    char* argv[MAX_ARGS];
    int argc = tokenize(line, argv);
    if (!argc) return 0;
    for (int i = 0; i < command_count; ++i)
        if (!strcmp(argv[0], commands[i].name)) return commands[i].fn(argc, argv);
    console::printf("%s: command not found (type 'help')\n", argv[0]);
    return 127;
}

int history_count() { return history_len; }

const char* cwd() { return current_dir; }

void set_cwd(const char* p) {
    strncpy(current_dir, p, path::MAX - 1);
    current_dir[path::MAX - 1] = 0;
}

bool confirm(const char* question) {
    char answer[MAX_LINE];
    console::write(question);
    console::write(" Type 'yes' to continue: ");
    read_line(answer);
    return !strcmp(answer, "yes");
}

bool resolve(const char* input, char* out) {
    if (path::resolve(current_dir, input, out)) return true;
    console::printf("%s: path too long\n", input);
    return false;
}
const char* history_entry(int i) { return history[i % HISTORY]; }

void run() {
    char line[MAX_LINE];
    char copy[MAX_LINE];
    for (;;) {
        prompt();
        read_line(line);
        add_history(line);
        strcpy(copy, line);
        execute(copy);
    }
}

} // namespace shell
