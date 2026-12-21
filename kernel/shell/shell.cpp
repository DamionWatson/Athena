#include "shell.h"
#include "../lib/console.h"
#include "../lib/string.h"
#include "../drivers/keyboard.h"
#include "../drivers/vga.h"
#include "../fs/path.h"
#include "../fs/vfs.h"
#include "../fs/tree.h"
#include "pager.h"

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

// ---- Tab completion ----
// The first word completes to a command name, later words to file and folder
// names. One match is filled in; several are filled in up to their common
// prefix, and a second Tab lists them.
constexpr int MAX_MATCHES = 256;

struct Matches {
    char (*names)[fs::NAME_MAX];
    bool* dirs;
    int count;
};

char lower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c; }

bool starts_with_ci(const char* s, const char* prefix) {
    for (; *prefix; ++s, ++prefix) if (lower(*s) != lower(*prefix)) return false;
    return true;
}

void add_match(Matches& m, const char* name, bool dir) {
    if (m.count >= MAX_MATCHES) return;
    strncpy(m.names[m.count], name, fs::NAME_MAX - 1);
    m.names[m.count][fs::NAME_MAX - 1] = 0;
    m.dirs[m.count] = dir;
    ++m.count;
}

void list_matches(const Matches& m) {
    int width = 4;
    for (int i = 0; i < m.count; ++i) {
        int n = static_cast<int>(strlen(m.names[i])) + (m.dirs[i] ? 1 : 0) + 2;
        if (n > width) width = n;
    }
    if (width > 80) width = 80;
    int per_row = 79 / width;
    if (per_row < 1) per_row = 1;
    console::putc('\n');
    for (int i = 0; i < m.count; ++i) {
        char item[fs::NAME_MAX + 2];
        ksnprintf(item, sizeof(item), "%s%s", m.names[i], m.dirs[i] ? "/" : "");
        console::printf("%-*s", width, item);
        if ((i + 1) % per_row == 0 || i == m.count - 1) console::putc('\n');
    }
}

// Completes the last word of buf (cursor is always at the end). Returns the new length.
int complete(char* buf, int len, bool list_if_ambiguous) {
    int start = len;
    while (start > 0 && buf[start - 1] != ' ') --start;
    bool quoted = buf[start] == '"';
    const char* word = buf + start + (quoted ? 1 : 0);
    bool first_word = true;
    for (int i = 0; i < start; ++i) if (buf[i] != ' ') { first_word = false; break; }

    Matches m{new char[MAX_MATCHES][fs::NAME_MAX], new bool[MAX_MATCHES], 0};
    if (!m.names || !m.dirs) { delete[] m.names; delete[] m.dirs; return len; }
    const char* prefix = word;
    char dir_part[path::MAX] = "";
    if (first_word) {
        for (int i = 0; i < shell::command_count; ++i)
            if (starts_with_ci(shell::commands[i].name, word)) add_match(m, shell::commands[i].name, false);
    } else {
        const char* slash = nullptr;
        for (const char* p = word; *p; ++p) if (*p == '/') slash = p;
        if (slash) {
            int n = static_cast<int>(slash - word) + 1;
            if (n >= path::MAX) n = path::MAX - 1;
            memcpy(dir_part, word, n);
            dir_part[n] = 0;
            prefix = slash + 1;
        }
        char dir[path::MAX];
        fs::DirList list;
        if (path::resolve(current_dir, dir_part[0] ? dir_part : ".", dir) && fs::list_dir(dir, &list, 1024) == fs::OK)
            for (int i = 0; i < list.count; ++i)
                if (starts_with_ci(list.items[i].name, prefix)) add_match(m, list.items[i].name, list.items[i].is_dir);
    }

    if (m.count > 0) {
        // Longest common prefix (case-insensitive; keep the first match's spelling).
        int common = static_cast<int>(strlen(m.names[0]));
        for (int i = 1; i < m.count; ++i) {
            int k = 0;
            while (k < common && m.names[i][k] && lower(m.names[i][k]) == lower(m.names[0][k])) ++k;
            common = k;
        }
        char repl[shell::MAX_LINE];
        int plen = static_cast<int>(strlen(prefix));
        bool needs_quote = false;
        for (int k = 0; k < common; ++k) if (m.names[0][k] == ' ') needs_quote = true;
        ksnprintf(repl, sizeof(repl), "%s%s%.*s", (quoted || needs_quote) ? "\"" : "", dir_part, common, m.names[0]);
        if (m.count == 1) {
            if (m.dirs[0]) strcat(repl, "/");
            else strcat(repl, (quoted || needs_quote) ? "\" " : " ");
        }
        int new_len = start + static_cast<int>(strlen(repl));
        bool grew = common > plen || m.count == 1;
        if (grew && new_len < shell::MAX_LINE) {
            erase_line(len - start);
            strcpy(buf + start, repl);
            console::write(buf + start);
            len = new_len;
        } else if (m.count > 1 && list_if_ambiguous) {
            list_matches(m);
            prompt();
            console::write(buf);
        }
    }
    delete[] m.names;
    delete[] m.dirs;
    return len;
}

// Read one line with backspace, history (up/down), Ctrl+C and Ctrl+L.
void read_line(char* buf) {
    int len = 0;
    int hist_pos = history_len;   // == history_len means "editing a new line"
    int last_key = 0;
    buf[0] = 0;
    for (;;) {
        int k = input::wait_key();
        int prev = last_key;
        last_key = k;
        if (k == KEY_TAB) {
            buf[len] = 0;
            len = complete(buf, len, prev == KEY_TAB);
            continue;
        }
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

static int run_command(char* line) {
    char* argv[MAX_ARGS];
    int argc = tokenize(line, argv);
    if (!argc) return 0;
    for (int i = 0; i < command_count; ++i)
        if (!strcmp(argv[0], commands[i].name)) return commands[i].fn(argc, argv);
    console::printf("%s: command not found (type 'help')\n", argv[0]);
    return 127;
}

static char* trim(char* s) {
    while (*s == ' ' || *s == '\t') ++s;
    char* e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t')) *--e = 0;
    if ((*s == '"' || *s == '\'') && e - s >= 2 && e[-1] == *s) { e[-1] = 0; ++s; }
    return s;
}

// Runs one command line. Supports `command | more`, `command > file` and
// `command >> file` (append): the command's output is captured in memory first.
int execute(char* line) {
    char* op = nullptr;
    char quote = 0;
    for (char* p = line; *p; ++p) {
        if (quote) { if (*p == quote) quote = 0; continue; }
        if (*p == '"' || *p == '\'') { quote = *p; continue; }
        if (*p == '|' || *p == '>') { op = p; break; }
    }
    if (!op) return run_command(line);

    bool pipe = *op == '|';
    bool append = !pipe && op[1] == '>';
    *op = 0;
    char* rest = trim(op + (append ? 2 : 1));
    if (pipe && strcmp(rest, "more")) {
        console::write("Only '| more' is supported after a pipe.\n");
        return 1;
    }
    char target[path::MAX];
    if (!pipe) {
        if (!*rest) { console::write("Missing file name after '>'.\n"); return 1; }
        if (!resolve(rest, target)) return 1;
    }

    console::capture_begin();
    int status = run_command(line);
    uint32_t len;
    char* out = console::capture_end(&len);
    if (!out) { console::write("Out of memory.\n"); return 1; }
    if (pipe) {
        pager::show(out, len);
    } else {
        int r;
        char* old = nullptr;
        uint32_t old_len = 0;
        if (append && (r = fs::read_file(target, &old, &old_len)) != fs::OK && r != fs::ERR_NOT_FOUND) {
            console::printf("%s: %s\n", target, fs::strerror(r));
            delete[] out;
            return 1;
        }
        if (old) {
            char* both = new char[old_len + len + 1];
            if (!both) { delete[] old; delete[] out; console::write("Out of memory.\n"); return 1; }
            memcpy(both, old, old_len);
            memcpy(both + old_len, out, len);
            r = fs::write_file(target, both, old_len + len);
            delete[] both;
            delete[] old;
        } else {
            r = fs::write_file(target, out, len);
        }
        if (r) { console::printf("%s: %s\n", target, fs::strerror(r)); status = 1; }
    }
    delete[] out;
    return status;
}

int history_count() { return history_len; }

const char* cwd() { return current_dir; }

void set_cwd(const char* p) {
    strncpy(current_dir, p, path::MAX - 1);
    current_dir[path::MAX - 1] = 0;
}

bool confirm(const char* question) {
    char answer[MAX_LINE];
    bool captured = console::capturing();
    console::capture_pause(true);              // the question must be seen even with `> file`
    console::write(question);
    console::write(" Type 'yes' to continue: ");
    read_line(answer);
    if (captured) console::capture_pause(false);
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
