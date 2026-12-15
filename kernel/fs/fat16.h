#pragma once
#include <stdint.h>

// FAT16 file system on the first FAT partition of the ATA disk.
// Paths are absolute and normalized ("/docs/a.txt", see path::resolve),
// names are 8.3 and case-insensitive. Names are reported in lower case.
namespace fs {

enum Error : int {
    OK = 0, ERR_NOT_FOUND = -1, ERR_EXISTS = -2, ERR_NOT_DIR = -3, ERR_IS_DIR = -4,
    ERR_NOT_EMPTY = -5, ERR_NO_SPACE = -6, ERR_BAD_NAME = -7, ERR_IO = -8,
    ERR_NOT_MOUNTED = -9, ERR_INVALID = -10, ERR_NO_MEMORY = -11,
};
const char* strerror(int err);

struct DirEntry {
    char name[13];
    bool is_dir;
    uint32_t size;
    uint16_t year; uint8_t month, day, hour, minute;
};

struct Info {
    char label[12];
    uint32_t part_lba, cluster_bytes, total_clusters, free_clusters;
};

bool mount();                     // returns false if no usable disk/partition
bool mounted();
int info(Info* out);
int stat(const char* path, DirEntry* out);

// Calls fn for each entry (not "." / ".."); fn returns false to stop.
using ListFn = bool (*)(const DirEntry& e, void* ctx);
int list(const char* path, ListFn fn, void* ctx);

// Reads a whole file into a new[]-allocated, NUL-terminated buffer (caller delete[]s it).
int read_file(const char* path, char** data, uint32_t* size);
// Creates or replaces a file.
int write_file(const char* path, const void* data, uint32_t size);
int mkdir(const char* path);
int remove(const char* path);     // a file or an empty directory
int rename(const char* from, const char* to);   // move/rename; `to` may be an existing directory

} // namespace fs
