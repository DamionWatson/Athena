#include "vfs.h"
#include "path.h"
#include "fat.h"
#include "ntfs.h"
#include "exfat.h"
#include "../lib/string.h"

namespace {

fs::Mount mounts[fs::MAX_MOUNTS];
int nmounts = 0;

// Splits a path into (mount, path inside the mount). "/mnt" and "/mnt/" return
// nullptr with *virtual_mnt = true.
const fs::Mount* route(const char* p, const char** inner, bool* virtual_mnt) {
    *virtual_mnt = false;
    if (!strncmp(p, "/mnt", 4) && (p[4] == 0 || p[4] == '/')) {
        const char* name = p + 4;
        while (*name == '/') ++name;
        if (!*name) { *virtual_mnt = true; return nullptr; }
        const char* end = name;
        while (*end && *end != '/') ++end;
        int len = static_cast<int>(end - name);
        for (int i = 0; i < nmounts; ++i) {
            if (mounts[i].name[0] && static_cast<int>(strlen(mounts[i].name)) == len &&
                !strncmp(mounts[i].name, name, len)) {
                *inner = *end ? end : "/";
                return &mounts[i];
            }
        }
        // fall through: maybe the root volume has a real "mnt" directory
    }
    for (int i = 0; i < nmounts; ++i)
        if (!mounts[i].name[0]) { *inner = p; return &mounts[i]; }
    return nullptr;
}

bool has_other_mounts() {
    for (int i = 0; i < nmounts; ++i) if (mounts[i].name[0]) return true;
    return false;
}

void fill_dir(fs::DirEntry* e, const char* name) {
    memset(e, 0, sizeof(*e));
    strncpy(e->name, name, fs::NAME_MAX - 1);
    e->is_dir = true;
}

struct RootListCtx { fs::ListFn fn; void* user; bool saw_mnt; bool stopped; };

bool root_list_cb(const fs::DirEntry& e, void* c) {
    auto* ctx = static_cast<RootListCtx*>(c);
    if (!strcmp(e.name, "mnt")) ctx->saw_mnt = true;
    if (!ctx->fn(e, ctx->user)) { ctx->stopped = true; return false; }
    return true;
}

} // namespace

namespace fs {

const char* strerror(int err) {
    switch (err) {
        case OK: return "success";
        case ERR_NOT_FOUND: return "no such file or directory";
        case ERR_EXISTS: return "already exists";
        case ERR_NOT_DIR: return "not a directory";
        case ERR_IS_DIR: return "is a directory";
        case ERR_NOT_EMPTY: return "directory not empty";
        case ERR_NO_SPACE: return "no space left";
        case ERR_BAD_NAME: return "invalid name (on FAT, new files need 8.3 names like NOTES.TXT)";
        case ERR_IO: return "disk I/O error";
        case ERR_NOT_MOUNTED: return "no file system mounted";
        case ERR_NO_MEMORY: return "out of memory";
        case ERR_READ_ONLY: return "read-only file system";
        case ERR_UNSUPPORTED: return "not supported for this file (compressed, encrypted, sparse or very fragmented?)";
        case ERR_CROSS_VOLUME: return "cannot move a directory to another volume";
        case ERR_TOO_BIG: return "too big for this operation";
        case ERR_EXISTING_ONLY: return "NTFS: TextOS can change existing files only";
        default: return "invalid operation";
    }
}

FileSystem* probe(BlockDevice* dev) {
    if (FileSystem* f = FatFs::probe(dev)) return f;
    if (FileSystem* f = NtfsFs::probe(dev)) return f;
    if (FileSystem* f = ExfatFs::probe(dev)) return f;
    return nullptr;
}

int mount(const char* name, FileSystem* f, BlockDevice* dev) {
    if (nmounts >= MAX_MOUNTS) return ERR_NO_SPACE;
    for (int i = 0; i < nmounts; ++i) if (!strcmp(mounts[i].name, name)) return ERR_EXISTS;
    strncpy(mounts[nmounts].name, name, sizeof(mounts[nmounts].name) - 1);
    mounts[nmounts].name[sizeof(mounts[nmounts].name) - 1] = 0;
    mounts[nmounts].fs = f;
    mounts[nmounts].dev = dev;
    ++nmounts;
    return OK;
}

int unmount(const char* name) {
    for (int i = 0; i < nmounts; ++i) {
        if (strcmp(mounts[i].name, name)) continue;
        delete mounts[i].fs;
        mounts[i] = mounts[--nmounts];
        return OK;
    }
    return ERR_NOT_FOUND;
}

int mount_count() { return nmounts; }
const Mount* mount_at(int i) { return i >= 0 && i < nmounts ? &mounts[i] : nullptr; }
const Mount* find_mount_for(BlockDevice* dev) {
    for (int i = 0; i < nmounts; ++i) if (mounts[i].dev == dev) return &mounts[i];
    return nullptr;
}
bool mounted() {
    for (int i = 0; i < nmounts; ++i) if (!mounts[i].name[0]) return true;
    return false;
}

int info(const char* p, Info* out) {
    const char* inner; bool vm;
    const Mount* m = route(p, &inner, &vm);
    if (!m) return vm ? ERR_INVALID : ERR_NOT_MOUNTED;
    return m->fs->info(out);
}

int stat(const char* p, DirEntry* out) {
    const char* inner; bool vm;
    const Mount* m = route(p, &inner, &vm);
    if (vm) { fill_dir(out, "mnt"); return OK; }
    if (!m) return ERR_NOT_MOUNTED;
    int r = m->fs->stat(inner, out);
    if (r == OK && inner[0] == '/' && inner[1] == 0 && m->name[0]) fill_dir(out, m->name);
    return r;
}

int list(const char* p, ListFn fn, void* ctx) {
    const char* inner; bool vm;
    const Mount* m = route(p, &inner, &vm);
    if (vm) {
        for (int i = 0; i < nmounts; ++i) {
            if (!mounts[i].name[0]) continue;
            DirEntry e;
            fill_dir(&e, mounts[i].name);
            if (!fn(e, ctx)) break;
        }
        return OK;
    }
    if (!m) return ERR_NOT_MOUNTED;
    if (!m->name[0] && p[0] == '/' && p[1] == 0) {          // root: add the virtual "mnt"
        RootListCtx rc{fn, ctx, false, false};
        int r = m->fs->list(inner, root_list_cb, &rc);
        if (r == OK && !rc.saw_mnt && !rc.stopped && has_other_mounts()) {
            DirEntry e;
            fill_dir(&e, "mnt");
            fn(e, ctx);
        }
        return r;
    }
    return m->fs->list(inner, fn, ctx);
}

int read_file(const char* p, char** data, uint32_t* size) {
    const char* inner; bool vm;
    const Mount* m = route(p, &inner, &vm);
    if (vm) return ERR_IS_DIR;
    if (!m) return ERR_NOT_MOUNTED;
    return m->fs->read_file(inner, data, size);
}

int write_file(const char* p, const void* data, uint32_t size) {
    const char* inner; bool vm;
    const Mount* m = route(p, &inner, &vm);
    if (vm) return ERR_IS_DIR;
    if (!m) return ERR_NOT_MOUNTED;
    return m->fs->write_file(inner, data, size);
}

int mkdir(const char* p) {
    const char* inner; bool vm;
    const Mount* m = route(p, &inner, &vm);
    if (vm) return ERR_EXISTS;
    if (!m) return ERR_NOT_MOUNTED;
    return m->fs->mkdir(inner);
}

int remove(const char* p) {
    const char* inner; bool vm;
    const Mount* m = route(p, &inner, &vm);
    if (vm || !m) return vm ? ERR_INVALID : ERR_NOT_MOUNTED;
    if (inner[0] == '/' && inner[1] == 0) return ERR_INVALID;   // a volume's root
    return m->fs->remove(inner);
}

int rename(const char* from, const char* to) {
    const char *in_from, *in_to; bool vm1, vm2;
    const Mount* a = route(from, &in_from, &vm1);
    const Mount* b = route(to, &in_to, &vm2);
    if (vm1 || vm2 || !a || !b) return (vm1 || vm2) ? ERR_INVALID : ERR_NOT_MOUNTED;
    if (in_from[0] == '/' && in_from[1] == 0) return ERR_INVALID;
    if (a == b) return a->fs->rename(in_from, in_to);

    // Different volumes: copy the file, then delete the original.
    DirEntry st;
    int r = a->fs->stat(in_from, &st);
    if (r) return r;
    if (st.is_dir) return ERR_CROSS_VOLUME;
    if (!a->fs->can_create()) return a->fs->read_only() ? ERR_READ_ONLY : ERR_EXISTING_ONLY;
    char dest[path::MAX];
    strncpy(dest, to, path::MAX - 1);
    dest[path::MAX - 1] = 0;
    DirEntry dst;
    if (stat(dest, &dst) == OK) {
        if (!dst.is_dir) return ERR_EXISTS;
        if (!path::join(to, path::basename(from), dest)) return ERR_INVALID;
        if (stat(dest, &dst) == OK) return ERR_EXISTS;
    }
    char* data;
    uint32_t size;
    r = a->fs->read_file(in_from, &data, &size);
    if (r) return r;
    r = write_file(dest, data, size);
    delete[] data;
    if (r) return r;
    return a->fs->remove(in_from);
}

} // namespace fs
