// File system shell commands: ls cd pwd cat mkdir rmdir rm cp mv touch write append df.
#include "shell.h"
#include "../fs/vfs.h"
#include "../fs/volumes.h"
#include "../apps/editor.h"
#include "../apps/files.h"
#include "../fs/tree.h"
#include "pager.h"
#include "../fs/path.h"
#include "../lib/console.h"
#include "../lib/string.h"
#include "../drivers/vga.h"

namespace {

int fail(const char* cmd, const char* p, int err) {
    console::printf("%s: %s: %s\n", cmd, p, fs::strerror(err));
    return 1;
}

bool need_args(int argc, int n, const char* usage) {
    if (argc >= n) return true;
    console::printf("usage: %s\n", usage);
    return false;
}

// ---- ls ----
constexpr int LS_MAX = 256;
struct LsCtx { fs::DirEntry* items; int count; bool truncated; };

bool ls_collect(const fs::DirEntry& e, void* c) {
    auto* ctx = static_cast<LsCtx*>(c);
    if (ctx->count >= LS_MAX) { ctx->truncated = true; return false; }
    ctx->items[ctx->count++] = e;
    return true;
}

bool ls_before(const fs::DirEntry& a, const fs::DirEntry& b) {
    if (a.is_dir != b.is_dir) return a.is_dir;          // directories first
    return strcmp(a.name, b.name) < 0;
}

} // namespace

int cmd_ls(int argc, char** argv) {
    char p[path::MAX];
    if (!shell::resolve(argc > 1 ? argv[1] : ".", p)) return 1;
    fs::DirEntry st;
    int r = fs::stat(p, &st);
    if (r) return fail("ls", p, r);
    if (!st.is_dir) {
        console::printf("%-12s %8u\n", st.name, st.size);
        return 0;
    }
    auto* items = new fs::DirEntry[LS_MAX];
    if (!items) return fail("ls", p, fs::ERR_NO_MEMORY);
    LsCtx ctx{items, 0, false};
    r = fs::list(p, ls_collect, &ctx);
    if (r) { delete[] items; return fail("ls", p, r); }

    for (int i = 1; i < ctx.count; ++i) {               // insertion sort
        fs::DirEntry x = items[i];
        int j = i - 1;
        while (j >= 0 && ls_before(x, items[j])) { items[j + 1] = items[j]; --j; }
        items[j + 1] = x;
    }
    uint32_t files = 0, bytes = 0;
    uint8_t normal = console::color();
    for (int i = 0; i < ctx.count; ++i) {
        const auto& e = items[i];
        if (e.is_dir) {
            console::set_color(vga::LIGHT_BLUE, normal >> 4);
            console::printf("%-24s", e.name);
            console::set_color(normal & 0x0F, normal >> 4);
            console::write("     <DIR>");
        } else {
            console::printf("%-24s %9u", e.name, e.size);
            ++files; bytes += e.size;
        }
        if (e.year) console::printf("  %04u-%02u-%02u %02u:%02u", e.year, e.month, e.day, e.hour, e.minute);
        console::putc('\n');
    }
    console::printf("%u file(s), %u bytes%s\n", files, bytes, ctx.truncated ? " (list truncated)" : "");
    delete[] items;
    return 0;
}

int cmd_cd(int argc, char** argv) {
    char p[path::MAX];
    if (!shell::resolve(argc > 1 ? argv[1] : "/", p)) return 1;
    fs::DirEntry st;
    int r = fs::stat(p, &st);
    if (r) return fail("cd", p, r);
    if (!st.is_dir) return fail("cd", p, fs::ERR_NOT_DIR);
    shell::set_cwd(p);
    return 0;
}

int cmd_pwd(int, char**) {
    console::printf("%s\n", shell::cwd());
    return 0;
}

int cmd_cat(int argc, char** argv) {
    if (!need_args(argc, 2, "cat <file>...")) return 1;
    int status = 0;
    for (int i = 1; i < argc; ++i) {
        char p[path::MAX];
        if (!shell::resolve(argv[i], p)) { status = 1; continue; }
        char* data;
        uint32_t size;
        int r = fs::read_file(p, &data, &size);
        if (r) { status = fail("cat", p, r); continue; }
        for (uint32_t k = 0; k < size; ++k) {
            char c = data[k];
            if (c == '\r') continue;
            if (c == '\n' || c == '\t' || (c >= 32 && c < 127)) console::putc(c);
            else console::putc('.');
        }
        if (size && data[size - 1] != '\n') console::putc('\n');
        delete[] data;
    }
    return status;
}

int cmd_mkdir(int argc, char** argv) {
    if (!need_args(argc, 2, "mkdir <dir>...")) return 1;
    int status = 0;
    for (int i = 1; i < argc; ++i) {
        char p[path::MAX];
        if (!shell::resolve(argv[i], p)) { status = 1; continue; }
        int r = fs::mkdir(p);
        if (r) status = fail("mkdir", p, r);
    }
    return status;
}

static int remove_checked(const char* cmd, const char* arg, bool want_dir) {
    char p[path::MAX];
    if (!shell::resolve(arg, p)) return 1;
    fs::DirEntry st;
    int r = fs::stat(p, &st);
    if (r) return fail(cmd, p, r);
    if (p[1] == 0) return fail(cmd, p, fs::ERR_INVALID);
    if (st.is_dir && !want_dir) {
        console::printf("rm: %s: is a directory (use rmdir)\n", p);
        return 1;
    }
    if (!st.is_dir && want_dir) return fail(cmd, p, fs::ERR_NOT_DIR);
    if (want_dir) {                                     // don't remove the directory we're in
        size_t n = strlen(p);
        const char* cwd = shell::cwd();
        if (!strncmp(cwd, p, n) && (cwd[n] == '/' || cwd[n] == 0)) {
            console::printf("rmdir: %s: is the current directory\n", p);
            return 1;
        }
    }
    r = fs::remove(p);
    return r ? fail(cmd, p, r) : 0;
}

// rm -r: delete a directory and everything in it (asks first).
static int remove_recursive(const char* arg) {
    char p[path::MAX];
    if (!shell::resolve(arg, p)) return 1;
    if (!strcmp(p, "/") || !strcmp(p, "/mnt") || (!strncmp(p, "/mnt/", 5) && !strchr(p + 5, '/')))
        return fail("rm", p, fs::ERR_INVALID);
    fs::TreeStats st;
    int r = fs::measure_tree(p, &st);
    if (r) return fail("rm", p, r);
    if (st.dirs) {
        char q[160];
        ksnprintf(q, sizeof(q), "Delete %s with %u folder(s) and %u file(s)?", p, st.dirs, st.files);
        if (!shell::confirm(q)) { console::write("Nothing deleted.\n"); return 1; }
    }
    r = fs::remove_tree(p);
    if (fs::is_within(shell::cwd(), p)) shell::set_cwd("/");
    return r ? fail("rm", p, r) : 0;
}

int cmd_rm(int argc, char** argv) {
    bool recursive = argc > 1 && !strcmp(argv[1], "-r");
    int first = recursive ? 2 : 1;
    if (!need_args(argc, first + 1, "rm [-r] <file>...")) return 1;
    int status = 0;
    for (int i = first; i < argc; ++i)
        status |= recursive ? remove_recursive(argv[i]) : remove_checked("rm", argv[i], false);
    return status;
}

int cmd_rmdir(int argc, char** argv) {
    if (!need_args(argc, 2, "rmdir <dir>...")) return 1;
    int status = 0;
    for (int i = 1; i < argc; ++i) status |= remove_checked("rmdir", argv[i], true);
    return status;
}

int cmd_cp(int argc, char** argv) {
    bool recursive = argc > 1 && !strcmp(argv[1], "-r");
    if (recursive) { --argc; ++argv; }
    if (!need_args(argc, 3, "cp [-r] <source> <dest>")) return 1;
    char src[path::MAX], dst[path::MAX];
    if (!shell::resolve(argv[1], src) || !shell::resolve(argv[2], dst)) return 1;
    fs::DirEntry sst;
    int sr = fs::stat(src, &sst);
    if (sr) return fail("cp", src, sr);
    if (sst.is_dir) {
        if (!recursive) { console::printf("cp: %s: is a directory (use cp -r)\n", src); return 1; }
        fs::DirEntry dst_st;
        if (fs::stat(dst, &dst_st) == fs::OK && dst_st.is_dir) {
            char joined[path::MAX];
            if (!path::join(dst, path::basename(src), joined)) return fail("cp", dst, fs::ERR_INVALID);
            strcpy(dst, joined);
        }
        fs::TreeStats stats;
        int r = fs::copy_tree(src, dst, true, nullptr, nullptr, &stats);
        if (r) return fail("cp", src, r);
        console::printf("Copied %u folder(s), %u file(s), %u bytes\n", stats.dirs, stats.files, stats.bytes);
        return 0;
    }
    fs::DirEntry st;
    if (fs::stat(dst, &st) == fs::OK && st.is_dir) {      // copy into a directory
        char joined[path::MAX];
        if (!path::join(dst, path::basename(src), joined)) return fail("cp", dst, fs::ERR_INVALID);
        strcpy(dst, joined);
    }
    if (!strcmp(src, dst)) { console::write("cp: source and destination are the same\n"); return 1; }
    char* data;
    uint32_t size;
    int r = fs::read_file(src, &data, &size);
    if (r) return fail("cp", src, r);
    r = fs::write_file(dst, data, size);
    delete[] data;
    return r ? fail("cp", dst, r) : 0;
}

int cmd_mv(int argc, char** argv) {
    if (!need_args(argc, 3, "mv <source> <dest>")) return 1;
    char src[path::MAX], dst[path::MAX];
    if (!shell::resolve(argv[1], src) || !shell::resolve(argv[2], dst)) return 1;
    if (src[1] == 0) return fail("mv", src, fs::ERR_INVALID);
    size_t n = strlen(src);
    const char* cwd = shell::cwd();
    int r = fs::rename(src, dst);
    if (r) return fail("mv", src, r);
    if (!strncmp(cwd, src, n) && (cwd[n] == '/' || cwd[n] == 0)) shell::set_cwd("/");   // we moved our own dir
    return 0;
}

int cmd_touch(int argc, char** argv) {
    if (!need_args(argc, 2, "touch <file>...")) return 1;
    int status = 0;
    for (int i = 1; i < argc; ++i) {
        char p[path::MAX];
        if (!shell::resolve(argv[i], p)) { status = 1; continue; }
        char* data = nullptr;
        uint32_t size = 0;
        int r = fs::read_file(p, &data, &size);           // rewrite to update the timestamp
        if (r && r != fs::ERR_NOT_FOUND) { status = fail("touch", p, r); continue; }
        r = fs::write_file(p, data, r ? 0 : size);
        delete[] data;
        if (r) status = fail("touch", p, r);
    }
    return status;
}

// Joins argv[from..] with spaces plus a newline. Returns a new[] buffer.
static char* join_args(int argc, char** argv, int from, uint32_t* len) {
    uint32_t n = 1;
    for (int i = from; i < argc; ++i) n += static_cast<uint32_t>(strlen(argv[i])) + 1;
    char* buf = new char[n + 1];
    uint32_t k = 0;
    for (int i = from; i < argc; ++i) {
        if (i > from) buf[k++] = ' ';
        for (const char* s = argv[i]; *s; ++s) buf[k++] = *s;
    }
    buf[k++] = '\n';
    buf[k] = 0;
    *len = k;
    return buf;
}

static int write_or_append(int argc, char** argv, bool append) {
    const char* cmd = append ? "append" : "write";
    if (!need_args(argc, 2, append ? "append <file> <text...>" : "write <file> <text...>")) return 1;
    char p[path::MAX];
    if (!shell::resolve(argv[1], p)) return 1;
    uint32_t tlen;
    char* text = join_args(argc, argv, 2, &tlen);
    if (argc == 2) tlen = 0;                              // `write f` makes an empty file
    int r;
    char* old = nullptr;
    uint32_t olen = 0;
    if (append && (r = fs::read_file(p, &old, &olen)) != fs::OK && r != fs::ERR_NOT_FOUND) {
        delete[] text;
        return fail(cmd, p, r);
    }
    if (old) {
        char* both = new char[olen + tlen + 1];
        memcpy(both, old, olen);
        memcpy(both + olen, text, tlen);
        r = fs::write_file(p, both, olen + tlen);
        delete[] both;
        delete[] old;
    } else {
        r = fs::write_file(p, text, tlen);
    }
    delete[] text;
    return r ? fail(cmd, p, r) : 0;
}

int cmd_write(int argc, char** argv) { return write_or_append(argc, argv, false); }
int cmd_append(int argc, char** argv) { return write_or_append(argc, argv, true); }

static void df_line(const char* mount_point, const fs::Info& info) {
    console::printf("%-14s %-6s %-12.12s %9u %9u %9u", mount_point, info.type, info.label[0] ? info.label : "-",
                    info.total_kb, info.total_kb - info.free_kb, info.free_kb);
    if (info.read_only && !info.note) console::write("  (read-only)");
    console::putc('\n');
    if (info.note) console::printf("%15s(%s%s)\n", "", info.read_only ? "read-only: " : "", info.note);
}

int cmd_df(int, char**) {
    console::printf("%-14s %-6s %-12s %9s %9s %9s\n", "Mounted on", "Type", "Label", "Size KiB", "Used KiB", "Free KiB");
    for (int i = 0; i < fs::mount_count(); ++i) {
        const fs::Mount* m = fs::mount_at(i);
        fs::Info info;
        if (m->fs->info(&info) != fs::OK) continue;
        char mp[24];
        if (m->name[0]) ksnprintf(mp, sizeof(mp), "/mnt/%s", m->name); else mp[0] = '/', mp[1] = 0;
        df_line(mp, info);
    }
    return 0;
}

int cmd_edit(int argc, char** argv) {
    if (argc < 2) return editor::run(nullptr, false);
    char p[path::MAX];
    if (!shell::resolve(argv[1], p)) return 1;
    return editor::run(p, false);
}

int cmd_view(int argc, char** argv) {
    if (!need_args(argc, 2, "view <file>")) return 1;
    char p[path::MAX];
    if (!shell::resolve(argv[1], p)) return 1;
    return editor::run(p, true);
}

int cmd_files(int argc, char** argv) {
    char p[path::MAX];
    if (!shell::resolve(argc > 1 ? argv[1] : ".", p)) return 1;
    return files::run(p);
}

int cmd_more(int argc, char** argv) {
    if (!need_args(argc, 2, "more <file>   (or: <command> | more)")) return 1;
    char p[path::MAX];
    if (!shell::resolve(argv[1], p)) return 1;
    char* data;
    uint32_t size;
    int r = fs::read_file(p, &data, &size);
    if (r) return fail("more", p, r);
    pager::show(data, size);
    delete[] data;
    return 0;
}
