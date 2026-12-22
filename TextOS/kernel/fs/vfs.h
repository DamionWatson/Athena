#pragma once
#include <stdint.h>

class BlockDevice;

// Virtual file system. Paths are absolute and normalized ("/docs/a.txt", see
// path::resolve). The boot volume is mounted at "/", every other volume at
// "/mnt/<name>" (e.g. /mnt/hd1p1). "/mnt" itself is a virtual directory.
namespace fs {

enum Error : int {
    OK = 0, ERR_NOT_FOUND = -1, ERR_EXISTS = -2, ERR_NOT_DIR = -3, ERR_IS_DIR = -4,
    ERR_NOT_EMPTY = -5, ERR_NO_SPACE = -6, ERR_BAD_NAME = -7, ERR_IO = -8,
    ERR_NOT_MOUNTED = -9, ERR_INVALID = -10, ERR_NO_MEMORY = -11, ERR_READ_ONLY = -12,
    ERR_UNSUPPORTED = -13, ERR_CROSS_VOLUME = -14, ERR_TOO_BIG = -15, ERR_EXISTING_ONLY = -16,
};
const char* strerror(int err);

constexpr int NAME_MAX = 256;

struct DirEntry {
    char name[NAME_MAX];
    bool is_dir;
    uint32_t size;
    uint16_t year; uint8_t month, day, hour, minute;
};

struct Info {
    char label[33];
    const char* type;           // "FAT16", "FAT32", "NTFS", ...
    bool read_only;
    uint32_t cluster_bytes;
    uint32_t total_kb, free_kb;
    const char* note = nullptr; // e.g. why a volume is read-only
};

using ListFn = bool (*)(const DirEntry& e, void* ctx);   // return false to stop

// One mounted file system. Paths given to it are relative to its own root
// but still start with "/".
class FileSystem {
public:
    virtual ~FileSystem() = default;
    virtual const char* type() const = 0;
    virtual bool read_only() const { return false; }
    // false where files can be changed but not created, deleted or renamed (NTFS)
    virtual bool can_create() const { return !read_only(); }
    virtual int info(Info* out) = 0;
    virtual int stat(const char* path, DirEntry* out) = 0;
    virtual int list(const char* path, ListFn fn, void* ctx) = 0;
    virtual int read_file(const char* path, char** data, uint32_t* size) = 0;
    virtual int write_file(const char*, const void*, uint32_t) { return ERR_READ_ONLY; }
    virtual int mkdir(const char*) { return ERR_READ_ONLY; }
    virtual int remove(const char*) { return ERR_READ_ONLY; }
    virtual int rename(const char*, const char*) { return ERR_READ_ONLY; }
};

// Detects the file system on a device (FAT12/16/32, NTFS, exFAT). nullptr if none.
FileSystem* probe(BlockDevice* dev);

// ---- mounts ----
struct Mount {
    char name[12];              // "" for the root mount
    FileSystem* fs;
    BlockDevice* dev;
};
constexpr int MAX_MOUNTS = 32;
int mount(const char* name, FileSystem* fs, BlockDevice* dev);   // name "" = root
int unmount(const char* name);                                   // deletes the FileSystem
int mount_count();
const Mount* mount_at(int i);
const Mount* find_mount_for(BlockDevice* dev);
bool mounted();                                                  // is there a root?

// ---- path-based API used by the shell and programs ----
int info(const char* path, Info* out);
int stat(const char* path, DirEntry* out);
int list(const char* path, ListFn fn, void* ctx);
// Reads a whole file into a new[]-allocated, NUL-terminated buffer (caller delete[]s it).
int read_file(const char* path, char** data, uint32_t* size);
int write_file(const char* path, const void* data, uint32_t size);   // create or replace
int mkdir(const char* path);
int remove(const char* path);              // a file or an empty directory
int rename(const char* from, const char* to);   // `to` may be an existing directory

} // namespace fs
