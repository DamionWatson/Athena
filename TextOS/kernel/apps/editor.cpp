#include "editor.h"
#include "../ui/tui.h"
#include "../fs/vfs.h"
#include "../fs/path.h"
#include "../shell/shell.h"
#include "../drivers/keyboard.h"
#include "../drivers/vga.h"
#include "../lib/console.h"
#include "../lib/string.h"

namespace {

using tui::attr;
constexpr uint8_t A_TEXT = attr(vga::LIGHT_GREY, vga::BLACK);
constexpr uint8_t A_GUTTER = attr(vga::DARK_GREY, vga::BLACK);
constexpr uint8_t A_TILDE = attr(vga::BLUE, vga::BLACK);
constexpr uint8_t A_CTRL = attr(vga::LIGHT_RED, vga::BLACK);
constexpr uint8_t A_MORE = attr(vga::DARK_GREY, vga::BLACK);
constexpr uint8_t A_TITLE = attr(vga::BLACK, vga::CYAN);
constexpr uint8_t A_KEY = attr(vga::BLACK, vga::LIGHT_GREY);
constexpr uint8_t A_HELP = attr(vga::LIGHT_GREY, vga::BLACK);
constexpr uint8_t A_MSG = attr(vga::YELLOW, vga::BLACK);
constexpr uint8_t A_ERR = attr(vga::WHITE, vga::RED);
constexpr uint8_t A_FOUND = attr(vga::BLACK, vga::BROWN);

constexpr int TEXT_TOP = 1, TEXT_ROWS = 22, MSG_ROW = 23, HELP_ROW = 24;
constexpr int TAB = 4;
constexpr uint32_t MAX_FILE = 4 * 1024 * 1024;

struct Line { char* s = nullptr; int len = 0, cap = 0; };

bool reserve(Line& l, int n) {
    if (n <= l.cap) return true;
    int c = l.cap ? l.cap : 16;
    while (c < n) c *= 2;
    char* p = new char[c];
    if (!p) return false;
    if (l.s) { memcpy(p, l.s, l.len); delete[] l.s; }
    l.s = p;
    l.cap = c;
    return true;
}

char lower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c; }

int digits(int n) { int d = 1; while (n >= 10) { n /= 10; ++d; } return d; }

class Editor {
public:
    explicit Editor(bool read_only) : view_(read_only) {}
    ~Editor() { free_lines(lines_, n_); free_clip(); }

    int load(const char* p);
    void new_empty() { insert_line(0, "", 0); message(false, "New file: ^S asks for a name."); }
    void run();

private:
    Line* lines_ = nullptr;
    int n_ = 0, cap_ = 0;
    int cx_ = 0, cy_ = 0, rowoff_ = 0, coloff_ = 0;
    bool view_;                    // opened with `view`
    bool fs_ro_ = false;           // file lives on a read-only volume
    bool dirty_ = false, crlf_ = false, final_nl_ = true;
    char path_[path::MAX] = {};
    char msg_[tui::W + 1] = {};
    bool msg_err_ = false;
    const char* prompt_label_ = nullptr;
    const char* prompt_buf_ = nullptr;
    char find_[64] = {};
    int hl_line_ = -1, hl_start_ = 0, hl_len_ = 0;
    Line* clip_ = nullptr;
    int nclip_ = 0, clip_cap_ = 0;
    bool last_cut_ = false;

    // buffer
    static void free_lines(Line* l, int n) { for (int i = 0; i < n; ++i) delete[] l[i].s; delete[] l; }
    void free_clip() { free_lines(clip_, nclip_); clip_ = nullptr; nclip_ = clip_cap_ = 0; }
    bool grow_lines(int need);
    bool insert_line(int at, const char* s, int len);
    void delete_line(int at);
    Line& cur() { return lines_[cy_]; }

    // display
    int gutter() const { int d = digits(n_); return (d < 3 ? 3 : d) + 1; }
    int text_width() const { return tui::W - gutter(); }
    static int rx_of(const Line& l, int cx);
    void scroll();
    void draw_line(int y, int row);
    void draw_help();
    void refresh();
    void message(bool err, const char* fmt, ...);

    // commands
    bool process(int key);
    bool prompt(const char* label, char* buf, int size);
    int ask_key(const char* question);
    bool save(bool ask_name);
    bool confirm_discard();
    void open_other();
    void find(bool ask);
    void go_to_line();
    void insert_char(char c);
    void newline();
    void backspace();
    void delete_char();
    void cut_line();
    void paste();
    bool editable();
};

bool Editor::grow_lines(int need) {
    if (need <= cap_) return true;
    int c = cap_ ? cap_ * 2 : 64;
    while (c < need) c *= 2;
    Line* p = new Line[c];
    if (!p) return false;
    for (int i = 0; i < n_; ++i) p[i] = lines_[i];
    delete[] lines_;
    lines_ = p;
    cap_ = c;
    return true;
}

bool Editor::insert_line(int at, const char* s, int len) {
    if (!grow_lines(n_ + 1)) return false;
    for (int i = n_; i > at; --i) lines_[i] = lines_[i - 1];
    lines_[at] = Line{};
    ++n_;
    if (!reserve(lines_[at], len + 1)) return false;
    memcpy(lines_[at].s, s, len);
    lines_[at].len = len;
    return true;
}

void Editor::delete_line(int at) {
    delete[] lines_[at].s;
    for (int i = at; i < n_ - 1; ++i) lines_[i] = lines_[i + 1];
    --n_;
    lines_[n_] = Line{};
}

int Editor::load(const char* p) {
    fs::DirEntry st;
    int r = fs::stat(p, &st);
    fs::Info info;
    bool ro = fs::info(p, &info) == fs::OK && info.read_only;
    if (r == fs::ERR_NOT_FOUND && !view_) {                // new file
        free_lines(lines_, n_);
        lines_ = nullptr; n_ = cap_ = 0;
        insert_line(0, "", 0);
        strncpy(path_, p, path::MAX - 1);
        cx_ = cy_ = rowoff_ = coloff_ = 0;
        dirty_ = crlf_ = false; final_nl_ = true; fs_ro_ = ro;
        message(false, "New file");
        return fs::OK;
    }
    if (r) return r;
    if (st.is_dir) return fs::ERR_IS_DIR;
    if (st.size > MAX_FILE) return fs::ERR_TOO_BIG;

    char* data;
    uint32_t size;
    r = fs::read_file(p, &data, &size);
    if (r) return r;

    // Split into lines into a fresh buffer, then swap it in.
    Line* old = lines_;
    int old_n = n_;
    lines_ = nullptr; n_ = cap_ = 0;
    bool crlf = false, binary = false, ok = true;
    uint32_t start = 0;
    for (uint32_t i = 0; i <= size && ok; ++i) {
        if (i < size && data[i] == 0) binary = true;
        if (i < size && data[i] != '\n') continue;
        if (i == size && start == size) break;            // nothing after the last newline
        int len = static_cast<int>(i - start);
        if (i < size && len && data[i - 1] == '\r') { --len; crlf = true; }
        ok = insert_line(n_, data + start, len);
        start = i + 1;
    }
    bool ends_nl = size == 0 || data[size - 1] == '\n';
    delete[] data;
    if (!ok) { free_lines(lines_, n_); lines_ = old; n_ = old_n; return fs::ERR_NO_MEMORY; }
    free_lines(old, old_n);
    if (n_ == 0) insert_line(0, "", 0);
    final_nl_ = ends_nl;
    crlf_ = crlf;
    fs_ro_ = ro;
    dirty_ = false;
    cx_ = cy_ = rowoff_ = coloff_ = 0;
    strncpy(path_, p, path::MAX - 1);
    path_[path::MAX - 1] = 0;
    if (binary) message(true, "This looks like a binary file; saving it may change it.");
    else if (fs_ro_ && !view_) message(false, "Read-only volume: you can look but not save.");
    else message(false, "Read %d line%s%s", n_, n_ == 1 ? "" : "s", crlf_ ? " (CRLF line endings kept)" : "");
    return fs::OK;
}

// ---------------------------------------------------------------- display

int Editor::rx_of(const Line& l, int cx) {
    int rx = 0;
    for (int i = 0; i < cx && i < l.len; ++i) rx = l.s[i] == '\t' ? (rx / TAB + 1) * TAB : rx + 1;
    return rx;
}

void Editor::scroll() {
    if (cy_ < rowoff_) rowoff_ = cy_;
    if (cy_ >= rowoff_ + TEXT_ROWS) rowoff_ = cy_ - TEXT_ROWS + 1;
    int rx = rx_of(cur(), cx_);
    int w = text_width() - 1;                       // keep one column for the '>' marker
    if (rx < coloff_) coloff_ = rx;
    if (rx >= coloff_ + w) coloff_ = rx - w + 1;
}

void Editor::draw_line(int y, int row) {
    int gw = gutter();
    if (row >= n_) { tui::put(gw - 2, y, '~', A_TILDE); return; }
    char num[12];
    ksnprintf(num, sizeof(num), "%d", row + 1);
    int nl = static_cast<int>(strlen(num));
    tui::text(gw - 1 - nl, y, num, A_GUTTER);

    const Line& l = lines_[row];
    int w = text_width();
    int rx = 0;
    for (int i = 0; i < l.len; ++i) {
        char c = l.s[i];
        int width = c == '\t' ? TAB - rx % TAB : 1;
        bool found = row == hl_line_ && i >= hl_start_ && i < hl_start_ + hl_len_;
        for (int k = 0; k < width; ++k, ++rx) {
            int col = rx - coloff_;
            if (col < 0) continue;
            if (col >= w) { tui::put(tui::W - 1, y, '>', A_MORE); return; }
            char shown = c == '\t' ? ' ' : (c >= 32 && c < 127) ? c : '?';
            uint8_t a = found ? A_FOUND : (c == '\t' || (c >= 32 && c < 127)) ? A_TEXT : A_CTRL;
            tui::put(gw + col, y, shown, a);
        }
    }
    if (coloff_ > 0 && rx > 0) tui::put(gw, y, '<', A_MORE);
}

void Editor::draw_help() {
    static const char* const edit_keys[][2] = {
        {"^S", "Save"}, {"^X", "Exit"}, {"^F", "Find"}, {"^N", "Next"}, {"^G", "Go to"},
        {"^K", "Cut"}, {"^U", "Paste"}, {"^O", "Open"}, {"^W", "Save as"},
    };
    static const char* const view_keys[][2] = {
        {"q", "Quit"}, {"Space", "Page down"}, {"b", "Page up"}, {"/", "Find"}, {"n", "Next"},
        {"^G", "Go to line"},
    };
    int x = 0;
    int count = view_ ? 6 : 9;
    for (int i = 0; i < count; ++i) {
        const char* key = view_ ? view_keys[i][0] : edit_keys[i][0];
        const char* label = view_ ? view_keys[i][1] : edit_keys[i][1];
        x += tui::text(x, HELP_ROW, key, A_KEY);
        tui::put(x++, HELP_ROW, ' ', A_HELP);
        x += tui::text(x, HELP_ROW, label, A_HELP);
        x += 1;
    }
}

void Editor::refresh() {
    scroll();
    tui::clear(A_TEXT);

    // title bar
    tui::fill(0, 0, tui::W, ' ', A_TITLE);
    char left[tui::W + 1];
    ksnprintf(left, sizeof(left), " %s: %s%s%s", view_ ? "View" : "Edit", path_[0] ? path_ : "[new file]",
              dirty_ ? " [modified]" : "", (fs_ro_ && !view_) ? " [read-only]" : "");
    char right[40];
    ksnprintf(right, sizeof(right), "Ln %d/%d  Col %d ", cy_ + 1, n_, rx_of(cur(), cx_) + 1);
    int rl = static_cast<int>(strlen(right));
    tui::text(0, 0, left, A_TITLE, tui::W - rl - 1);
    tui::text(tui::W - rl, 0, right, A_TITLE);

    for (int y = 0; y < TEXT_ROWS; ++y) draw_line(TEXT_TOP + y, rowoff_ + y);

    if (prompt_label_) {
        int x = tui::text(0, MSG_ROW, prompt_label_, A_MSG);
        int len = static_cast<int>(strlen(prompt_buf_));
        int room = tui::W - x - 1;
        const char* shown = len > room ? prompt_buf_ + (len - room) : prompt_buf_;
        int n = tui::text(x, MSG_ROW, shown, A_TEXT);
        tui::cursor(x + n, MSG_ROW);
    } else {
        if (msg_[0]) tui::text(0, MSG_ROW, msg_, msg_err_ ? A_ERR : A_MSG);
        tui::cursor(gutter() + rx_of(cur(), cx_) - coloff_, TEXT_TOP + cy_ - rowoff_);
    }
    draw_help();
    tui::flush();
}

void Editor::message(bool err, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    kvsnprintf(msg_, sizeof(msg_), fmt, ap);
    va_end(ap);
    msg_err_ = err;
}

// ---------------------------------------------------------------- prompts

bool Editor::prompt(const char* label, char* buf, int size) {
    int len = static_cast<int>(strlen(buf));
    prompt_label_ = label;
    prompt_buf_ = buf;
    bool ok = false;
    for (;;) {
        refresh();
        int k = input::wait_key();
        if (k == KEY_ENTER) { ok = true; break; }
        if (k == KEY_CTRL('c') || k == KEY_ESC) break;
        if (k == KEY_BACKSPACE) { if (len) buf[--len] = 0; }
        else if (k >= 32 && k < 127 && len < size - 1) { buf[len++] = static_cast<char>(k); buf[len] = 0; }
    }
    prompt_label_ = nullptr;
    msg_[0] = 0;
    return ok;
}

int Editor::ask_key(const char* question) {
    message(false, "%s", question);
    refresh();
    int k = input::wait_key();
    msg_[0] = 0;
    return k;
}

// ---------------------------------------------------------------- file commands

bool Editor::save(bool ask_name) {
    if (view_ || fs_ro_) {
        if (!ask_name || view_) { message(true, "This file is on a read-only volume. Use ^W to save a copy elsewhere."); return false; }
    }
    char target[path::MAX];
    strcpy(target, path_);
    if (ask_name || !path_[0]) {
        char name[path::MAX];
        strcpy(name, path_);
        if (!prompt("Save as: ", name, sizeof(name)) || !name[0]) { message(false, "Not saved."); return false; }
        if (!path::resolve(shell::cwd(), name, target)) { message(true, "Path too long."); return false; }
    }

    uint32_t eol = crlf_ ? 2 : 1;
    uint32_t total = 0;
    for (int i = 0; i < n_; ++i) total += static_cast<uint32_t>(lines_[i].len) + eol;
    char* buf = new char[total + 1];
    if (!buf) { message(true, "Out of memory."); return false; }
    uint32_t k = 0;
    for (int i = 0; i < n_; ++i) {
        memcpy(buf + k, lines_[i].s, lines_[i].len);
        k += lines_[i].len;
        if (i < n_ - 1 || final_nl_) {
            if (crlf_) buf[k++] = '\r';
            buf[k++] = '\n';
        }
    }
    int r = fs::write_file(target, buf, k);
    delete[] buf;
    if (r) { message(true, "Cannot save %s: %s", target, fs::strerror(r)); return false; }
    if (strcmp(target, path_)) {
        strcpy(path_, target);
        fs::Info info;
        fs_ro_ = fs::info(path_, &info) == fs::OK && info.read_only;
    }
    dirty_ = false;
    message(false, "Saved %d line%s (%u bytes) to %s", n_, n_ == 1 ? "" : "s", k, path_);
    return true;
}

// True if it is fine to throw away the buffer (saved, or the user said so).
bool Editor::confirm_discard() {
    if (!dirty_) return true;
    for (;;) {
        int k = ask_key("Save changes? (y)es, (n)o, ^C cancel");
        if (k == 'y' || k == 'Y') return save(false);
        if (k == 'n' || k == 'N') return true;
        if (k == KEY_CTRL('c') || k == KEY_ESC) { message(false, "Cancelled."); return false; }
    }
}

void Editor::open_other() {
    if (!confirm_discard()) return;
    char name[path::MAX] = {};
    if (!prompt("Open file: ", name, sizeof(name)) || !name[0]) return;
    char p[path::MAX];
    if (!path::resolve(shell::cwd(), name, p)) { message(true, "Path too long."); return; }
    int r = load(p);
    if (r) message(true, "Cannot open %s: %s", p, fs::strerror(r));
}

void Editor::find(bool ask) {
    if (ask || !find_[0]) {
        if (!prompt("Find: ", find_, sizeof(find_)) || !find_[0]) return;
    }
    int flen = static_cast<int>(strlen(find_));
    // Search forward from just after the cursor, wrapping around once.
    for (int step = 0; step <= n_; ++step) {
        int row = (cy_ + step) % n_;
        const Line& l = lines_[row];
        int from = step == 0 ? cx_ + 1 : 0;
        if (step == n_) from = 0;                 // back on the starting line, before the cursor
        for (int i = from; i + flen <= l.len; ++i) {
            if (step == n_ && i > cx_) break;
            int j = 0;
            while (j < flen && lower(l.s[i + j]) == lower(find_[j])) ++j;
            if (j < flen) continue;
            bool wrapped = cy_ + step >= n_ || (step == n_);
            cy_ = row;
            cx_ = i;
            hl_line_ = row; hl_start_ = i; hl_len_ = flen;
            if (wrapped) message(false, "Search wrapped to the top.");
            return;
        }
    }
    message(true, "Not found: %s", find_);
}

void Editor::go_to_line() {
    char buf[12] = {};
    if (!prompt("Go to line: ", buf, sizeof(buf)) || !buf[0]) return;
    uint32_t n;
    if (!parse_uint(buf, &n) || n == 0) { message(true, "Not a line number: %s", buf); return; }
    cy_ = static_cast<int>(n) > n_ ? n_ - 1 : static_cast<int>(n) - 1;
    cx_ = 0;
    rowoff_ = cy_ > TEXT_ROWS / 2 ? cy_ - TEXT_ROWS / 2 : 0;
}

// ---------------------------------------------------------------- editing

bool Editor::editable() {
    if (view_) return false;
    if (fs_ro_) message(true, "Read-only volume: changes can only be saved elsewhere with ^W.");
    return true;
}

void Editor::insert_char(char c) {
    Line& l = cur();
    if (!reserve(l, l.len + 1)) { message(true, "Out of memory."); return; }
    memmove(l.s + cx_ + 1, l.s + cx_, l.len - cx_);
    l.s[cx_++] = c;
    ++l.len;
    dirty_ = true;
}

void Editor::newline() {
    Line& l = cur();
    int indent = 0;                               // keep the current line's indentation
    while (indent < l.len && indent < cx_ && (l.s[indent] == ' ' || l.s[indent] == '\t')) ++indent;
    int rest = l.len - cx_;
    char* tmp = new char[indent + rest + 1];
    if (!tmp) { message(true, "Out of memory."); return; }
    memcpy(tmp, l.s, indent);
    memcpy(tmp + indent, l.s + cx_, rest);
    l.len = cx_;
    if (!insert_line(cy_ + 1, tmp, indent + rest)) message(true, "Out of memory.");
    delete[] tmp;
    ++cy_;
    cx_ = indent;
    dirty_ = true;
}

void Editor::backspace() {
    if (cx_ > 0) {
        Line& l = cur();
        memmove(l.s + cx_ - 1, l.s + cx_, l.len - cx_);
        --l.len;
        --cx_;
        dirty_ = true;
    } else if (cy_ > 0) {
        Line& prev = lines_[cy_ - 1];
        Line& l = cur();
        int plen = prev.len;
        if (!reserve(prev, prev.len + l.len)) { message(true, "Out of memory."); return; }
        memcpy(prev.s + prev.len, l.s, l.len);
        prev.len += l.len;
        delete_line(cy_);
        --cy_;
        cx_ = plen;
        dirty_ = true;
    }
}

void Editor::delete_char() {
    Line& l = cur();
    if (cx_ < l.len) {
        memmove(l.s + cx_, l.s + cx_ + 1, l.len - cx_ - 1);
        --l.len;
        dirty_ = true;
    } else if (cy_ < n_ - 1) {
        Line& next = lines_[cy_ + 1];
        if (!reserve(l, l.len + next.len)) { message(true, "Out of memory."); return; }
        memcpy(l.s + l.len, next.s, next.len);
        l.len += next.len;
        delete_line(cy_ + 1);
        dirty_ = true;
    }
}

void Editor::cut_line() {
    if (!last_cut_) { free_clip(); }
    if (nclip_ == clip_cap_) {
        int c = clip_cap_ ? clip_cap_ * 2 : 16;
        Line* p = new Line[c];
        if (!p) { message(true, "Out of memory."); return; }
        for (int i = 0; i < nclip_; ++i) p[i] = clip_[i];
        delete[] clip_;
        clip_ = p;
        clip_cap_ = c;
    }
    Line copy{};
    reserve(copy, cur().len + 1);
    memcpy(copy.s, cur().s, cur().len);
    copy.len = cur().len;
    clip_[nclip_++] = copy;
    if (n_ == 1) cur().len = 0;
    else {
        delete_line(cy_);
        if (cy_ >= n_) cy_ = n_ - 1;
    }
    cx_ = 0;
    dirty_ = true;
    message(false, "Cut %d line%s (^U pastes)", nclip_, nclip_ == 1 ? "" : "s");
}

void Editor::paste() {
    if (!nclip_) { message(false, "Nothing to paste: cut lines with ^K first."); return; }
    for (int i = 0; i < nclip_; ++i)
        if (!insert_line(cy_ + i, clip_[i].s, clip_[i].len)) { message(true, "Out of memory."); return; }
    cy_ += nclip_;
    cx_ = 0;
    dirty_ = true;
}

// ---------------------------------------------------------------- main loop

// Returns false when the editor should close.
bool Editor::process(int k) {
    bool was_cut = last_cut_;
    last_cut_ = false;
    msg_[0] = 0;
    hl_line_ = -1;

    if (view_) {                                  // pager keys
        if (k == 'q' || k == 'Q') return false;
        if (k == ' ') k = KEY_PGDN;
        else if (k == 'b') k = KEY_PGUP;
        else if (k == '/') k = KEY_CTRL('f');
        else if (k == 'n') k = KEY_CTRL('n');
        else if (k == 'g') { cy_ = 0; cx_ = 0; return true; }
        else if (k == 'G') { cy_ = n_ - 1; cx_ = 0; return true; }
    }

    switch (k) {
        case KEY_UP: if (cy_ > 0) --cy_; break;
        case KEY_DOWN: if (cy_ < n_ - 1) ++cy_; break;
        case KEY_LEFT:
            if (cx_ > 0) --cx_;
            else if (cy_ > 0) { --cy_; cx_ = cur().len; }
            break;
        case KEY_RIGHT:
            if (cx_ < cur().len) ++cx_;
            else if (cy_ < n_ - 1) { ++cy_; cx_ = 0; }
            break;
        case KEY_HOME: case KEY_CTRL('a'): cx_ = 0; break;
        case KEY_END: case KEY_CTRL('e'): cx_ = cur().len; break;
        case KEY_PGUP:
            cy_ = cy_ > TEXT_ROWS ? cy_ - TEXT_ROWS : 0;
            rowoff_ = rowoff_ > TEXT_ROWS ? rowoff_ - TEXT_ROWS : 0;
            break;
        case KEY_PGDN:
            cy_ = cy_ + TEXT_ROWS < n_ ? cy_ + TEXT_ROWS : n_ - 1;
            rowoff_ = rowoff_ + TEXT_ROWS < n_ ? rowoff_ + TEXT_ROWS : rowoff_;
            break;
        case KEY_CTRL('x'): case KEY_CTRL('q'):
            return !confirm_discard();
        case KEY_CTRL('s'): if (!view_) save(false); break;
        case KEY_CTRL('w'): save(true); break;
        case KEY_CTRL('o'): if (!view_) open_other(); break;
        case KEY_CTRL('f'): find(true); break;
        case KEY_CTRL('n'): case KEY_F3: find(false); break;
        case KEY_CTRL('g'): go_to_line(); break;
        case KEY_CTRL('c'):
            message(false, view_ ? "Press q to quit." : "Press ^X to exit (^S saves first).");
            break;
        default: {
            bool edit_key = k == KEY_ENTER || k == KEY_BACKSPACE || k == KEY_DELETE || k == KEY_TAB ||
                            k == KEY_CTRL('k') || k == KEY_CTRL('u') || (k >= 32 && k < 127);
            if (!edit_key) break;
            if (!editable()) { message(true, "View mode: press q to quit, or use 'edit' to change the file."); break; }
            if (k == KEY_ENTER) newline();
            else if (k == KEY_BACKSPACE) backspace();
            else if (k == KEY_DELETE) delete_char();
            else if (k == KEY_TAB) { int n = TAB - rx_of(cur(), cx_) % TAB; while (n--) insert_char(' '); }
            else if (k == KEY_CTRL('k')) { last_cut_ = was_cut; cut_line(); last_cut_ = true; }
            else if (k == KEY_CTRL('u')) paste();
            else insert_char(static_cast<char>(k));
        }
    }
    if (cx_ > cur().len) cx_ = cur().len;
    return true;
}

void Editor::run() {
    tui::begin();
    for (;;) {
        refresh();
        if (!process(input::wait_key())) break;
    }
    tui::end();
}

} // namespace

namespace editor {

int run(const char* p, bool read_only) {
    Editor* ed = new Editor(read_only);
    if (!ed) { console::write("editor: out of memory\n"); return 1; }
    int r = fs::OK;
    if (p) r = ed->load(p);
    else ed->new_empty();
    if (p && r) {
        console::printf("%s: %s: %s\n", read_only ? "view" : "edit", p, fs::strerror(r));
        delete ed;
        return 1;
    }
    ed->run();
    delete ed;
    return 0;
}

} // namespace editor
