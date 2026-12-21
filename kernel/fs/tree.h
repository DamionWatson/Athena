#pragma once
#include <stdint.h>
#include "vfs.h"

// Whole-tree helpers on top of the path-based VFS API: list a directory into an
// array, and copy, move or delete files and directories recursively. Used by the
// file explorer and by `cp -r` / `rm -r`.
namespace fs {

// A directory listing held in memory, sorted: directories first, then by name
// (case-insensitive).
struct DirList {
    DirEntry* items = nullptr;
    int count = 0, cap = 0;
    bool truncated = false;
    ~DirList() { delete[] items; }
    void clear() { delete[] items; items = nullptr; count = cap = 0; truncated = false; }
};
int list_dir(const char* path, DirList* out, int max_entries = 4096);
int name_compare(const char* a, const char* b);           // case-insensitive

// True if `p` is `dir` itself or somewhere below it.
bool is_within(const char* p, const char* dir);

// Called before each file or directory is processed (for progress display).
// Return false to stop; the operation then fails with ERR_INVALID.
using TreeFn = bool (*)(const char* path, void* ctx);

struct TreeStats { uint32_t files = 0, dirs = 0, bytes = 0; };

// Copies a file or a directory tree to `dst` (the new path, not its parent).
// Existing files are replaced only with `overwrite`; existing directories are merged.
int copy_tree(const char* src, const char* dst, bool overwrite, TreeFn fn = nullptr, void* ctx = nullptr,
              TreeStats* stats = nullptr);
// Renames when both paths are on one volume, otherwise copies and then deletes.
int move_tree(const char* src, const char* dst, bool overwrite, TreeFn fn = nullptr, void* ctx = nullptr);
// Deletes a file or a directory with everything in it.
int remove_tree(const char* p, TreeFn fn = nullptr, void* ctx = nullptr, TreeStats* stats = nullptr);
// Counts what a tree holds (for "Delete 3 folders, 20 files?" questions).
int measure_tree(const char* p, TreeStats* stats);

} // namespace fs
