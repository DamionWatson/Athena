// Two-pane file explorer, in the style of the classic DOS file managers.
// Each pane shows one folder; Tab switches between them. Copy and move go from
// the active pane to the folder shown in the other pane.
#include "files.h"
#include "editor.h"
#include "../ui/tui.h"
#include "../fs/vfs.h"
#include "../fs/tree.h"
#include "../fs/path.h"
#include "../shell/shell.h"
#include "../drivers/keyboard.h"
#include "../drivers/vga.h"
#include "../lib/console.h"
#include "../lib/string.h"

namespace {

using tui::attr;
constexpr uint8_t A_TITLE   = attr(vga::BLACK, vga::CYAN);
constexpr uint8_t A_BORDER  = attr(vga::CYAN, vga::BLACK);
constexpr uint8_t A_BORDER_ACTIVE = attr(vga::LIGHT_CYAN, vga::BLACK);
constexpr uint8_t A_PATH    = attr(vga::LIGHT_GREY, vga::BLACK);
constexpr uint8_t A_PATH_ACTIVE = attr(vga::BLACK, vga::LIGHT_GREY);
constexpr uint8_t A_DIR     = attr(vga::WHITE, vga::BLACK);
constexpr uint8_t A_FILE    = attr(vga::LIGHT_GREY, vga::BLACK);
constexpr uint8_t A_MARKED  = attr(vga::YELLOW, vga::BLACK);
constexpr uint8_t A_CURSOR  = attr(vga::BLACK, vga::CYAN);
constexpr uint8_t A_CURSOR_MARKED = attr(vga::YELLOW, vga::CYAN);
constexpr uint8_t A_INFO    = attr(vga::LIGHT_GREY, vga::BLACK);
constexpr uint8_t A_MSG     = attr(vga::YELLOW, vga::BLACK);
constexpr uint8_t A_ERR     = attr(vga::WHITE, vga::RED);
constexpr uint8_t A_KEYNUM  = attr(vga::LIGHT_GREY, vga::BLACK);
constexpr uint8_t A_KEY     = attr(vga::BLACK, vga::CYAN);
constexpr uint8_t A_BOX     = attr(vga::WHITE, vga::BLUE);

constexpr int PANE_W = 40;
constexpr int TOP = 1;                 // border row with the path
constexpr int LIST_TOP = 2, LIST_ROWS = 19;
constexpr int BOTTOM = LIST_TOP + LIST_ROWS;   // border row with the summary (21)
constexpr int INFO_ROW = 22, MSG_ROW = 23, KEY_ROW = 24;
constexpr int NAME_W = 27, SIZE_W = 9;

// CP437 single-line box characters.
constexpr char H_LINE = static_cast<char>(0xC4), V_LINE = static_cast<char>(0xB3);
constexpr char TL = static_cast<char>(0xDA), TR = static_cast<char>(0xBF);
constexpr char BL = static_cast<char>(0xC0), BR = static_cast<char>(0xD9);

void human_size(uint32_t bytes, char* out, int size) {
    if (bytes < 1000000) ksnprintf(out, size, "%u", bytes);
    else if (bytes < 10000u * 1024) ksnprintf(out, size, "%uK", (bytes + 1023) / 1024);
    else ksnprintf(out, size, "%uM", (bytes + (1u << 20) - 1) >> 20);
}

void human_kb(uint32_t kb, char* out, int size) {
    if (kb < 10000) ksnprintf(out, size, "%u KiB", kb);
    else ksnprintf(out, size, "%u MiB", kb / 1024);
}

// Is this a path the explorer must never delete or rename: "/", "/mnt" or a volume root?
bool protected_path(const char* p) {
    if (!strcmp(p, "/") || !strcmp(p, "/mnt")) return true;
    return !strncmp(p, "/mnt/", 5) && !strchr(p + 5, '/');
}

struct Pane {
    char path[path::MAX] = "/";
    fs::DirList list;
    uint8_t* marks = nullptr;
    int marked = 0;
    int sel = 0, top = 0;
    bool has_parent = false;
    bool read_only = false;
    bool have_info = false;
    fs::Info info{};

    ~Pane() { delete[] marks; }
    int rows() const { return list.count + (has_parent ? 1 : 0); }
    // Entry under row `r`, or nullptr for the ".." row.
    const fs::DirEntry* entry(int r) const {
        int i = r - (has_parent ? 1 : 0);
        return (i >= 0 && i < list.count) ? &list.items[i] : nullptr;
    }
    bool is_marked(int r) const {
        int i = r - (has_parent ? 1 : 0);
        return marks && i >= 0 && i < list.count && marks[i];
    }
};

class Explorer {
public:
    explicit Explorer(const char* start);
    void run();
    const char* active_path() const { return panes_[active_].path; }

private:
    Pane panes_[2];
    int active_ = 0;
    char msg_[tui::W + 1] = {};
    bool msg_err_ = false;
    const char* prompt_label_ = nullptr;
    const char* prompt_buf_ = nullptr;
    const char* progress_verb_ = nullptr;
    bool quit_ = false;

    Pane& cur() { return panes_[active_]; }
    Pane& other() { return panes_[1 - active_]; }

    void load(Pane& p, const char* select = nullptr);
    void reload_all();
    void message(bool err, const char* fmt, ...);
    void draw();
    void draw_pane(int i);
    void draw_info();
    void draw_keys();
    bool prompt(const char* label, char* buf, int size);
    int ask_key(const char* fmt, ...);
    void move_sel(int delta);
    void select_name(Pane& p, const char* name);

    // commands
    void process(int key);
    void enter();
    void go_parent();
    void toggle_mark();
    void invert_marks();
    int targets(const char** names, int max);
    void copy_or_move(bool move);
    void rename();
    void make_dir();
    void new_file();
    void remove();
    void open_file(bool read_only);
    void go_to();
    void show_help();
    static bool progress(const char* p, void* ctx);
};

Explorer::Explorer(const char* start) {
    strncpy(panes_[0].path, start, path::MAX - 1);
    strncpy(panes_[1].path, start, path::MAX - 1);
    load(panes_[0]);
    load(panes_[1]);
}

void Explorer::message(bool err, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    kvsnprintf(msg_, sizeof(msg_), fmt, ap);
    va_end(ap);
    msg_err_ = err;
}

void Explorer::select_name(Pane& p, const char* name) {
    for (int r = 0; r < p.rows(); ++r) {
        const fs::DirEntry* e = p.entry(r);
        if (e && !strcmp(e->name, name)) { p.sel = r; return; }
    }
}

// Lists the pane's folder. If it is gone (deleted from the other pane), climbs
// to the nearest parent that still exists.
void Explorer::load(Pane& p, const char* select) {
    int r;
    for (;;) {
        r = fs::list_dir(p.path, &p.list);
        if (r == fs::OK || !strcmp(p.path, "/")) break;
        char parent[path::MAX];
        path::resolve(p.path, "..", parent);
        strcpy(p.path, parent);
    }
    if (r) message(true, "Cannot read %s: %s", p.path, fs::strerror(r));
    delete[] p.marks;
    p.marks = p.list.count ? new uint8_t[p.list.count] : nullptr;
    if (p.marks) memset(p.marks, 0, p.list.count);
    p.marked = 0;
    p.has_parent = strcmp(p.path, "/") != 0;
    p.have_info = fs::info(p.path, &p.info) == fs::OK;
    p.read_only = p.have_info && p.info.read_only;
    if (select) { p.sel = 0; select_name(p, select); }
    if (p.sel >= p.rows()) p.sel = p.rows() - 1;
    if (p.sel < 0) p.sel = 0;
    if (p.top > p.sel) p.top = p.sel;
}

void Explorer::reload_all() {
    for (Pane& p : panes_) {
        char keep[fs::NAME_MAX] = {};
        const fs::DirEntry* e = p.entry(p.sel);
        if (e) strcpy(keep, e->name);
        load(p, keep[0] ? keep : nullptr);
    }
}

// ---------------------------------------------------------------- drawing

void Explorer::draw_pane(int i) {
    Pane& p = panes_[i];
    bool active = i == active_;
    int x0 = i * PANE_W;
    uint8_t ab = active ? A_BORDER_ACTIVE : A_BORDER;

    // Frame.
    tui::put(x0, TOP, TL, ab);
    tui::fill(x0 + 1, TOP, PANE_W - 2, H_LINE, ab);
    tui::put(x0 + PANE_W - 1, TOP, TR, ab);
    for (int y = LIST_TOP; y < BOTTOM; ++y) {
        tui::put(x0, y, V_LINE, ab);
        tui::put(x0 + PANE_W - 1, y, V_LINE, ab);
    }
    tui::put(x0, BOTTOM, BL, ab);
    tui::fill(x0 + 1, BOTTOM, PANE_W - 2, H_LINE, ab);
    tui::put(x0 + PANE_W - 1, BOTTOM, BR, ab);

    // Path in the top border (the tail of it if it is long).
    char title[PANE_W];
    int len = static_cast<int>(strlen(p.path));
    int room = PANE_W - 6;
    if (len > room) ksnprintf(title, sizeof(title), " ...%s ", p.path + len - (room - 3));
    else ksnprintf(title, sizeof(title), " %s ", p.path);
    tui::text(x0 + 2, TOP, title, active ? A_PATH_ACTIVE : A_PATH);
    if (p.read_only) tui::text(x0 + PANE_W - 7, TOP, " RO ", ab);

    // Entries.
    if (p.sel < p.top) p.top = p.sel;
    if (p.sel >= p.top + LIST_ROWS) p.top = p.sel - LIST_ROWS + 1;
    for (int row = 0; row < LIST_ROWS; ++row) {
        int r = p.top + row;
        int y = LIST_TOP + row;
        tui::fill(x0 + 1, y, PANE_W - 2, ' ', A_FILE);
        if (r >= p.rows()) continue;
        const fs::DirEntry* e = p.entry(r);
        bool marked = p.is_marked(r);
        bool cursor = active && r == p.sel;
        uint8_t a = marked ? A_MARKED : (!e || e->is_dir) ? A_DIR : A_FILE;
        if (cursor) a = marked ? A_CURSOR_MARKED : A_CURSOR;
        char name[NAME_W + 2], size[16];
        if (!e) { strcpy(name, ".."); strcpy(size, "<UP>"); }
        else {
            int n = static_cast<int>(strlen(e->name));
            if (n > NAME_W - 1) {        // keep the end of long names (the extension) visible
                memcpy(name, e->name, NAME_W - 5);
                name[NAME_W - 5] = 0;
                strcat(name, "~");
                strcat(name, e->name + n - 3);
            } else {
                strcpy(name, e->name);
            }
            if (e->is_dir) { strcat(name, "/"); strcpy(size, "<DIR>"); }
            else human_size(e->size, size, sizeof(size));
        }
        char line[PANE_W];
        ksnprintf(line, sizeof(line), "%c%-*s%*s ", marked ? '*' : ' ', NAME_W, name, SIZE_W, size);
        tui::text(x0 + 1, y, line, a, PANE_W - 2);
    }

    // Summary in the bottom border.
    char sum[PANE_W];
    if (p.marked) {
        uint32_t bytes = 0;
        for (int k = 0; k < p.list.count; ++k)
            if (p.marks[k] && !p.list.items[k].is_dir) bytes += p.list.items[k].size;
        char b[16];
        human_size(bytes, b, sizeof(b));
        ksnprintf(sum, sizeof(sum), " %d marked, %s bytes ", p.marked, b);
    } else {
        int dirs = 0;
        for (int k = 0; k < p.list.count; ++k) dirs += p.list.items[k].is_dir;
        char freeb[16] = "";
        if (p.have_info) human_kb(p.info.free_kb, freeb, sizeof(freeb));
        int nfiles = p.list.count - dirs;
        ksnprintf(sum, sizeof(sum), " %d folder%s, %d file%s%s%s%s ", dirs, dirs == 1 ? "" : "s",
                  nfiles, nfiles == 1 ? "" : "s", p.have_info ? ", " : "", freeb, p.have_info ? " free" : "");
    }
    tui::text(x0 + 2, BOTTOM, sum, ab, PANE_W - 4);
}

void Explorer::draw_info() {
    tui::fill(0, INFO_ROW, tui::W, ' ', A_INFO);
    Pane& p = cur();
    const fs::DirEntry* e = p.entry(p.sel);
    char line[tui::W + 1];
    if (!e) {
        ksnprintf(line, sizeof(line), " ..  (parent folder)");
    } else {
        char date[24] = "";
        if (e->year) ksnprintf(date, sizeof(date), "%04u-%02u-%02u %02u:%02u", e->year, e->month, e->day, e->hour, e->minute);
        if (e->is_dir) ksnprintf(line, sizeof(line), " %.48s  folder  %s", e->name, date);
        else ksnprintf(line, sizeof(line), " %.48s  %u bytes  %s", e->name, e->size, date);
    }
    tui::text(0, INFO_ROW, line, A_INFO);
    if (p.have_info) {
        char vol[32];
        ksnprintf(vol, sizeof(vol), "%s %s ", p.info.type, p.info.label[0] ? p.info.label : "");
        int n = static_cast<int>(strlen(vol));
        tui::text(tui::W - n, INFO_ROW, vol, attr(vga::DARK_GREY, vga::BLACK));
    }
}

void Explorer::draw_keys() {
    static const char* const labels[10] = {"Help", "Rename", "View", "Edit", "Copy", "Move", "Mkdir", "Delete", "MkFile", "Quit"};
    int x = 0;
    for (int i = 0; i < 10; ++i) {
        char num[4];
        ksnprintf(num, sizeof(num), "%d", i + 1);
        x += tui::text(x, KEY_ROW, num, A_KEYNUM);
        int w = (i == 9 ? tui::W - x : 8 - static_cast<int>(strlen(num)));
        tui::fill(x, KEY_ROW, w, ' ', A_KEY);
        tui::text(x, KEY_ROW, labels[i], A_KEY, w);
        x += w;
    }
}

void Explorer::draw() {
    tui::clear(A_FILE);
    tui::fill(0, 0, tui::W, ' ', A_TITLE);
    tui::text(1, 0, "TextOS Files", A_TITLE);
    tui::text(tui::W - 35, 0, "Tab: other pane   F1 or ?: help", A_TITLE);
    draw_pane(0);
    draw_pane(1);
    draw_info();
    tui::fill(0, MSG_ROW, tui::W, ' ', A_MSG);
    if (prompt_label_) {
        int x = tui::text(0, MSG_ROW, prompt_label_, A_MSG);
        int len = static_cast<int>(strlen(prompt_buf_));
        int room = tui::W - 1 - x;
        const char* shown = len > room ? prompt_buf_ + len - room : prompt_buf_;
        int n = tui::text(x, MSG_ROW, shown, attr(vga::WHITE, vga::BLACK));
        tui::cursor(x + n, MSG_ROW);
    } else {
        if (msg_[0]) tui::text(0, MSG_ROW, msg_, msg_err_ ? A_ERR : A_MSG);
        tui::cursor(-1, 0);
    }
    draw_keys();
    tui::flush();
}

bool Explorer::prompt(const char* label, char* buf, int size) {
    int len = static_cast<int>(strlen(buf));
    prompt_label_ = label;
    prompt_buf_ = buf;
    bool ok = false;
    for (;;) {
        draw();
        int k = input::wait_key();
        if (k == KEY_ENTER) { ok = true; break; }
        if (k == KEY_ESC || k == KEY_CTRL('c')) break;
        if (k == KEY_BACKSPACE) { if (len) buf[--len] = 0; }
        else if (k == KEY_CTRL('u')) { len = 0; buf[0] = 0; }
        else if (k >= 32 && k < 127 && len < size - 1) { buf[len++] = static_cast<char>(k); buf[len] = 0; }
    }
    prompt_label_ = nullptr;
    msg_[0] = 0;
    return ok;
}

int Explorer::ask_key(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    kvsnprintf(msg_, sizeof(msg_), fmt, ap);
    va_end(ap);
    msg_err_ = false;
    draw();
    int k = input::wait_key();
    msg_[0] = 0;
    if (k >= 'A' && k <= 'Z') k += 32;
    return k;
}

bool Explorer::progress(const char* p, void* ctx) {
    auto* self = static_cast<Explorer*>(ctx);
    self->message(false, "%s %.60s ...  (Esc stops)", self->progress_verb_, p);
    tui::fill(0, MSG_ROW, tui::W, ' ', A_MSG);
    tui::text(0, MSG_ROW, self->msg_, A_MSG);
    tui::flush();
    int k = input::poll();
    return k != KEY_ESC && k != KEY_CTRL('c');
}

// ---------------------------------------------------------------- commands

void Explorer::move_sel(int delta) {
    Pane& p = cur();
    p.sel += delta;
    if (p.sel >= p.rows()) p.sel = p.rows() - 1;
    if (p.sel < 0) p.sel = 0;
}

void Explorer::go_parent() {
    Pane& p = cur();
    if (!p.has_parent) return;
    char child[fs::NAME_MAX];
    strcpy(child, path::basename(p.path));
    char parent[path::MAX];
    path::resolve(p.path, "..", parent);
    strcpy(p.path, parent);
    load(p, child);
}

void Explorer::enter() {
    Pane& p = cur();
    const fs::DirEntry* e = p.entry(p.sel);
    if (!e) { go_parent(); return; }
    if (!e->is_dir) { open_file(false); return; }
    char next[path::MAX];
    if (!path::join(p.path, e->name, next)) { message(true, "Path too long."); return; }
    strcpy(p.path, next);
    p.sel = p.top = 0;
    load(p);
}

void Explorer::toggle_mark() {
    Pane& p = cur();
    int i = p.sel - (p.has_parent ? 1 : 0);
    if (i >= 0 && i < p.list.count) {
        p.marks[i] = !p.marks[i];
        p.marked += p.marks[i] ? 1 : -1;
    }
    move_sel(1);
}

void Explorer::invert_marks() {
    Pane& p = cur();
    p.marked = 0;
    for (int i = 0; i < p.list.count; ++i) {
        p.marks[i] = !p.marks[i];
        p.marked += p.marks[i];
    }
}

// The names an operation works on: the marked entries, or else the one under the cursor.
int Explorer::targets(const char** names, int max) {
    Pane& p = cur();
    int n = 0;
    if (p.marked) {
        for (int i = 0; i < p.list.count && n < max; ++i)
            if (p.marks[i]) names[n++] = p.list.items[i].name;
    } else if (const fs::DirEntry* e = p.entry(p.sel)) {
        names[n++] = e->name;
    }
    return n;
}

constexpr int MAX_TARGETS = 512;

void Explorer::copy_or_move(bool move) {
    const char* verb = move ? "Move" : "Copy";
    const char** names = new const char*[MAX_TARGETS];
    int n = targets(names, MAX_TARGETS);
    if (!n) { delete[] names; message(true, "Nothing selected: move the cursor to a file or mark some with Space."); return; }

    char label[80];
    if (n == 1) ksnprintf(label, sizeof(label), "%s %.30s to: ", verb, names[0]);
    else ksnprintf(label, sizeof(label), "%s %d items to: ", verb, n);
    char dest[path::MAX];
    strcpy(dest, other().path);
    if (!prompt(label, dest, sizeof(dest)) || !dest[0]) { delete[] names; message(false, "Cancelled."); return; }
    char target[path::MAX];
    if (!path::resolve(cur().path, dest, target)) { delete[] names; message(true, "Path too long."); return; }
    fs::DirEntry st;
    bool into_dir = fs::stat(target, &st) == fs::OK && st.is_dir;
    if (!into_dir && n > 1) { delete[] names; message(true, "%s is not a folder.", target); return; }

    progress_verb_ = move ? "Moving" : "Copying";
    bool all = false;
    int done = 0, err = fs::OK;
    char failed[path::MAX] = "";
    for (int i = 0; i < n; ++i) {
        char src[path::MAX], dst[path::MAX];
        if (!path::join(cur().path, names[i], src)) { err = fs::ERR_INVALID; break; }
        if (into_dir) { if (!path::join(target, names[i], dst)) { err = fs::ERR_INVALID; break; } }
        else strcpy(dst, target);
        if (!strcmp(src, dst)) { err = fs::ERR_EXISTS; strcpy(failed, src); break; }
        if (move && protected_path(src)) { err = fs::ERR_INVALID; strcpy(failed, src); break; }
        if (fs::is_within(dst, src)) { message(true, "Cannot %s a folder into itself.", move ? "move" : "copy"); err = 1; break; }
        bool overwrite = all;
        if (!all && fs::stat(dst, &st) == fs::OK) {
            int k = ask_key("%.40s exists. Replace? (y)es, (n)o, (a)ll, Esc cancels", dst);
            if (k == 'a') all = overwrite = true;
            else if (k == 'y') overwrite = true;
            else if (k == 'n') continue;
            else { err = 1; message(false, "Cancelled."); break; }
        }
        int r = move ? fs::move_tree(src, dst, overwrite, progress, this)
                     : fs::copy_tree(src, dst, overwrite, progress, this);
        if (r) { err = r; strcpy(failed, src); break; }
        ++done;
    }
    delete[] names;
    reload_all();
    if (err == 1) return;                               // message already set
    if (err == fs::ERR_INVALID && !failed[0]) message(false, "Stopped after %d item%s.", done, done == 1 ? "" : "s");
    else if (err) message(true, "%s failed: %.40s: %s", verb, failed, fs::strerror(err));
    else message(false, "%s %d item%s to %s", move ? "Moved" : "Copied", done, done == 1 ? "" : "s", target);
}

void Explorer::rename() {
    Pane& p = cur();
    const fs::DirEntry* e = p.entry(p.sel);
    if (!e) return;
    char from[path::MAX];
    if (!path::join(p.path, e->name, from)) return;
    if (protected_path(from)) { message(true, "A volume cannot be renamed here."); return; }
    char name[path::MAX];
    strcpy(name, e->name);
    if (!prompt("Rename to: ", name, sizeof(name)) || !name[0] || !strcmp(name, e->name)) { message(false, "Not renamed."); return; }
    char to[path::MAX];
    if (!path::resolve(p.path, name, to)) { message(true, "Path too long."); return; }
    int r = fs::rename(from, to);
    if (r) { message(true, "Cannot rename: %s", fs::strerror(r)); return; }
    char base[fs::NAME_MAX];
    strcpy(base, path::basename(to));
    load(other());
    load(p, base);
    message(false, "Renamed to %s", to);
}

void Explorer::make_dir() {
    char name[path::MAX] = "";
    if (!prompt("New folder name: ", name, sizeof(name)) || !name[0]) { message(false, "Cancelled."); return; }
    char p[path::MAX];
    if (!path::resolve(cur().path, name, p)) { message(true, "Path too long."); return; }
    int r = fs::mkdir(p);
    if (r) { message(true, "Cannot create %s: %s", p, fs::strerror(r)); return; }
    char base[fs::NAME_MAX];
    strcpy(base, path::basename(p));
    load(other());
    load(cur(), base);
    message(false, "Created folder %s", p);
}

void Explorer::new_file() {
    char name[path::MAX] = "";
    if (!prompt("New file name: ", name, sizeof(name)) || !name[0]) { message(false, "Cancelled."); return; }
    char p[path::MAX];
    if (!path::resolve(cur().path, name, p)) { message(true, "Path too long."); return; }
    fs::DirEntry st;
    if (fs::stat(p, &st) == fs::OK) { message(true, "%s already exists.", p); return; }
    int r = fs::write_file(p, "", 0);
    if (r) { message(true, "Cannot create %s: %s", p, fs::strerror(r)); return; }
    char base[fs::NAME_MAX];
    strcpy(base, path::basename(p));
    load(other());
    load(cur(), base);
    open_file(false);
}

void Explorer::remove() {
    const char** names = new const char*[MAX_TARGETS];
    int n = targets(names, MAX_TARGETS);
    if (!n) { delete[] names; message(true, "Nothing selected."); return; }
    fs::TreeStats total;
    for (int i = 0; i < n; ++i) {
        char p[path::MAX];
        if (!path::join(cur().path, names[i], p)) continue;
        if (protected_path(p)) { delete[] names; message(true, "%s is a volume and cannot be deleted.", p); return; }
        fs::measure_tree(p, &total);
    }
    char what[64];
    if (n == 1 && !total.dirs) ksnprintf(what, sizeof(what), "%.40s", names[0]);
    else if (!total.dirs) ksnprintf(what, sizeof(what), "%u files", total.files);
    else ksnprintf(what, sizeof(what), "%u folder%s and %u file%s", total.dirs, total.dirs == 1 ? "" : "s",
                   total.files, total.files == 1 ? "" : "s");
    char size[16];
    human_size(total.bytes, size, sizeof(size));
    int k = ask_key("Delete %s (%s bytes)? (y)es / (n)o", what, size);
    if (k != 'y') { delete[] names; message(false, "Nothing deleted."); return; }

    progress_verb_ = "Deleting";
    fs::TreeStats done;
    int err = fs::OK;
    char failed[path::MAX] = "";
    for (int i = 0; i < n && !err; ++i) {
        char p[path::MAX];
        if (!path::join(cur().path, names[i], p)) continue;
        err = fs::remove_tree(p, progress, this, &done);
        if (err) strcpy(failed, p);
        if (fs::is_within(shell::cwd(), p)) shell::set_cwd("/");
    }
    delete[] names;
    reload_all();
    if (err) message(true, "Delete failed: %.40s: %s", failed, fs::strerror(err));
    else message(false, "Deleted %u file%s and %u folder%s", done.files, done.files == 1 ? "" : "s",
                 done.dirs, done.dirs == 1 ? "" : "s");
}

void Explorer::open_file(bool read_only) {
    Pane& p = cur();
    const fs::DirEntry* e = p.entry(p.sel);
    if (!e) { go_parent(); return; }
    if (e->is_dir) { enter(); return; }
    char f[path::MAX];
    if (!path::join(p.path, e->name, f)) return;
    int r = editor::run(f, read_only);
    tui::begin();                      // the editor gave the screen back to the console
    reload_all();
    if (r) message(true, "Cannot open %s", f);
}

void Explorer::go_to() {
    char where[path::MAX];
    strcpy(where, cur().path);
    if (!prompt("Go to folder: ", where, sizeof(where)) || !where[0]) { msg_[0] = 0; return; }
    char p[path::MAX];
    if (!path::resolve(cur().path, where, p)) { message(true, "Path too long."); return; }
    fs::DirEntry st;
    int r = fs::stat(p, &st);
    if (r || !st.is_dir) { message(true, "%s: %s", p, fs::strerror(r ? r : fs::ERR_NOT_DIR)); return; }
    strcpy(cur().path, p);
    cur().sel = cur().top = 0;
    load(cur());
}

void Explorer::show_help() {
    static const char* const lines[] = {
        "Up/Down PgUp/PgDn Home/End   move",
        "Enter      open folder / edit file",
        "Backspace  parent folder",
        "Tab        switch pane",
        "Space/Ins  mark or unmark, * invert",
        "F2  r      rename",
        "F3  v      view file (read-only)",
        "F4  e      edit file",
        "F5  c      copy to the other pane",
        "F6  m      move to the other pane",
        "F7  n      new folder",
        "F8  d Del  delete (asks first)",
        "F9  f      new file",
        "g          go to a folder (try /mnt)",
        "=          other pane shows this folder",
        "Ctrl+R     refresh",
        "F10 q Esc  quit to the shell",
    };
    constexpr int N = sizeof(lines) / sizeof(lines[0]);
    constexpr int W = 44, X = (tui::W - W) / 2, Y = 2;
    draw();
    tui::fill(X, Y, W, ' ', A_BOX);
    tui::text(X + 2, Y, "Files: keys", A_BOX);
    for (int i = 0; i < N; ++i) {
        tui::fill(X, Y + 1 + i, W, ' ', A_BOX);
        tui::text(X + 2, Y + 1 + i, lines[i], A_BOX);
    }
    tui::fill(X, Y + 1 + N, W, ' ', A_BOX);
    tui::text(X + 2, Y + 1 + N, "Press any key", A_BOX);
    tui::cursor(-1, 0);
    tui::flush();
    input::wait_key();
}

void Explorer::process(int k) {
    msg_[0] = 0;
    switch (k) {
        case KEY_UP: move_sel(-1); break;
        case KEY_DOWN: move_sel(1); break;
        case KEY_PGUP: move_sel(-(LIST_ROWS - 1)); break;
        case KEY_PGDN: move_sel(LIST_ROWS - 1); break;
        case KEY_HOME: cur().sel = 0; break;
        case KEY_END: cur().sel = cur().rows() - 1; break;
        case KEY_TAB: case KEY_LEFT: case KEY_RIGHT: active_ = 1 - active_; break;
        case KEY_ENTER: enter(); break;
        case KEY_BACKSPACE: go_parent(); break;
        case ' ': case KEY_INSERT: toggle_mark(); break;
        case '*': invert_marks(); break;
        case KEY_F1: case '?': case 'h': show_help(); break;
        case KEY_F2: case 'r': rename(); break;
        case KEY_F3: case 'v': open_file(true); break;
        case KEY_F4: case 'e': open_file(false); break;
        case KEY_F5: case 'c': copy_or_move(false); break;
        case KEY_F6: case 'm': copy_or_move(true); break;
        case KEY_F7: case 'n': make_dir(); break;
        case KEY_F8: case 'd': case KEY_DELETE: remove(); break;
        case KEY_F9: case 'f': new_file(); break;
        case 'g': go_to(); break;
        case '=': strcpy(other().path, cur().path); load(other()); break;
        case KEY_CTRL('r'): reload_all(); message(false, "Refreshed."); break;
        case KEY_F10: case 'q': case KEY_ESC: quit_ = true; break;
        default: break;
    }
}

void Explorer::run() {
    tui::begin();
    message(false, "F1 or ? shows the keys.");
    while (!quit_) {
        draw();
        process(input::wait_key());
    }
    tui::end();
}

} // namespace

namespace files {

int run(const char* start) {
    fs::DirEntry st;
    int r = fs::stat(start, &st);
    if (r || !st.is_dir) {
        console::printf("files: %s: %s\n", start, fs::strerror(r ? r : fs::ERR_NOT_DIR));
        return 1;
    }
    Explorer* ex = new Explorer(start);
    if (!ex) { console::write("files: out of memory\n"); return 1; }
    ex->run();
    shell::set_cwd(ex->active_path());
    delete ex;
    return 0;
}

} // namespace files
