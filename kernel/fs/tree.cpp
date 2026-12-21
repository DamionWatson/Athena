#include "tree.h"
#include "path.h"
#include "../lib/string.h"

namespace fs {
namespace {

char lower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c; }

struct Collect { DirList* list; int max; int err; };

bool collect(const DirEntry& e, void* c) {
    auto* ctx = static_cast<Collect*>(c);
    DirList* l = ctx->list;
    if (!strcmp(e.name, ".") || !strcmp(e.name, "..")) return true;
    if (l->count >= ctx->max) { l->truncated = true; return false; }
    if (l->count == l->cap) {
        int cap = l->cap ? l->cap * 2 : 32;
        if (cap > ctx->max) cap = ctx->max;
        auto* items = new DirEntry[cap];
        if (!items) { ctx->err = ERR_NO_MEMORY; return false; }
        if (l->items) memcpy(items, l->items, sizeof(DirEntry) * l->count);
        delete[] l->items;
        l->items = items;
        l->cap = cap;
    }
    l->items[l->count++] = e;
    return true;
}

bool before(const DirEntry& a, const DirEntry& b) {
    if (a.is_dir != b.is_dir) return a.is_dir;
    return name_compare(a.name, b.name) < 0;
}

// Shell sort: the lists can hold thousands of entries.
void sort(DirEntry* v, int n) {
    for (int gap = n / 2; gap > 0; gap /= 2)
        for (int i = gap; i < n; ++i) {
            DirEntry x = v[i];
            int j = i;
            while (j >= gap && before(x, v[j - gap])) { v[j] = v[j - gap]; j -= gap; }
            v[j] = x;
        }
}

int copy_file(const char* src, const char* dst, bool overwrite, TreeStats* stats) {
    DirEntry st;
    if (stat(dst, &st) == OK) {
        if (st.is_dir) return ERR_IS_DIR;
        if (!overwrite) return ERR_EXISTS;
    }
    char* data;
    uint32_t size;
    int r = read_file(src, &data, &size);
    if (r) return r;
    r = write_file(dst, data, size);
    delete[] data;
    if (!r && stats) { ++stats->files; stats->bytes += size; }
    return r;
}

} // namespace

int name_compare(const char* a, const char* b) {
    for (;; ++a, ++b) {
        char x = lower(*a), y = lower(*b);
        if (x != y || !x) return static_cast<unsigned char>(x) - static_cast<unsigned char>(y);
    }
}

int list_dir(const char* p, DirList* out, int max_entries) {
    out->clear();
    Collect c{out, max_entries, OK};
    int r = list(p, collect, &c);
    if (!r) r = c.err;
    if (r) { out->clear(); return r; }
    sort(out->items, out->count);
    return OK;
}

bool is_within(const char* p, const char* dir) {
    size_t n = strlen(dir);
    if (n == 1 && dir[0] == '/') return true;
    return !strncmp(p, dir, n) && (p[n] == 0 || p[n] == '/');
}

int copy_tree(const char* src, const char* dst, bool overwrite, TreeFn fn, void* ctx, TreeStats* stats) {
    if (!strcmp(src, dst)) return ERR_EXISTS;
    if (is_within(dst, src)) return ERR_INVALID;               // into itself
    if (fn && !fn(src, ctx)) return ERR_INVALID;
    DirEntry st;
    int r = stat(src, &st);
    if (r) return r;
    if (!st.is_dir) return copy_file(src, dst, overwrite, stats);

    DirEntry dst_st;
    if (stat(dst, &dst_st) == OK) {
        if (!dst_st.is_dir) return ERR_EXISTS;
    } else if ((r = mkdir(dst)) != OK) {
        return r;
    }
    if (stats) ++stats->dirs;
    DirList list;
    if ((r = list_dir(src, &list)) != OK) return r;
    for (int i = 0; i < list.count; ++i) {
        char s[path::MAX], d[path::MAX];
        if (!path::join(src, list.items[i].name, s) || !path::join(dst, list.items[i].name, d)) return ERR_INVALID;
        if ((r = copy_tree(s, d, overwrite, fn, ctx, stats)) != OK) return r;
    }
    return OK;
}

int remove_tree(const char* p, TreeFn fn, void* ctx, TreeStats* stats) {
    if (fn && !fn(p, ctx)) return ERR_INVALID;
    DirEntry st;
    int r = stat(p, &st);
    if (r) return r;
    if (st.is_dir) {
        DirList list;
        if ((r = list_dir(p, &list)) != OK) return r;
        for (int i = 0; i < list.count; ++i) {
            char c[path::MAX];
            if (!path::join(p, list.items[i].name, c)) return ERR_INVALID;
            if ((r = remove_tree(c, fn, ctx, stats)) != OK) return r;
        }
    }
    r = remove(p);
    if (!r && stats) { if (st.is_dir) ++stats->dirs; else { ++stats->files; stats->bytes += st.size; } }
    return r;
}

int move_tree(const char* src, const char* dst, bool overwrite, TreeFn fn, void* ctx) {
    if (is_within(dst, src)) return ERR_INVALID;
    DirEntry st;
    if (stat(dst, &st) == OK) {
        if (!overwrite || st.is_dir) return ERR_EXISTS;
        int r = remove(dst);
        if (r) return r;
    }
    if (fn && !fn(src, ctx)) return ERR_INVALID;
    int r = rename(src, dst);
    if (r != ERR_CROSS_VOLUME) return r;
    if ((r = copy_tree(src, dst, overwrite, fn, ctx)) != OK) return r;
    return remove_tree(src);
}

int measure_tree(const char* p, TreeStats* stats) {
    DirEntry st;
    int r = stat(p, &st);
    if (r) return r;
    if (!st.is_dir) { ++stats->files; stats->bytes += st.size; return OK; }
    ++stats->dirs;
    DirList list;
    if ((r = list_dir(p, &list)) != OK) return r;
    for (int i = 0; i < list.count; ++i) {
        char c[path::MAX];
        if (!path::join(p, list.items[i].name, c)) return ERR_INVALID;
        if ((r = measure_tree(c, stats)) != OK) return r;
    }
    return OK;
}

} // namespace fs
