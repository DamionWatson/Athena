#pragma once
#include "vfs.h"
#include "../block/blockdev.h"

// FAT12 / FAT16 / FAT32 file system: read and write, subdirectories,
// long file names on read (new names are created as 8.3).
class FatFs : public fs::FileSystem {
public:
    static FatFs* probe(BlockDevice* dev);
    // Formats `dev` as FAT16 or FAT32 (bits = 16 or 32). Returns an fs::Error.
    static int format(BlockDevice* dev, int bits, const char* label);

    ~FatFs() override;
    const char* type() const override;
    int info(fs::Info* out) override;
    int stat(const char* path, fs::DirEntry* out) override;
    int list(const char* path, fs::ListFn fn, void* ctx) override;
    int read_file(const char* path, char** data, uint32_t* size) override;
    int write_file(const char* path, const void* data, uint32_t size) override;
    int mkdir(const char* path) override;
    int remove(const char* path) override;
    int rename(const char* from, const char* to) override;

    struct RawEntry;
    struct Slot { uint32_t lba; uint16_t index; };
    using WalkFn = bool (*)(RawEntry* e, Slot s, bool* dirty, const char* long_name, void* ctx);

private:
    explicit FatFs(BlockDevice* dev) : dev_(dev) {}
    bool mount();

    // FAT table access (through a small sector cache)
    uint8_t* fat_sector(uint32_t index);
    uint32_t fat_get(uint32_t c);
    void fat_set(uint32_t c, uint32_t v);
    bool fat_flush();
    bool is_end(uint32_t c) const;
    uint32_t eoc() const;
    uint32_t alloc_cluster(bool zero);
    void free_chain(uint32_t c);
    uint32_t free_count();
    bool fsinfo_invalidate();

    uint32_t cluster_lba(uint32_t c) const { return data_lba_ + (c - 2) * spc_; }
    uint32_t root_dir() const { return bits_ == 32 ? root_cluster_ : 0; }
    uint32_t dir_of(uint32_t c) const { return c ? c : root_dir(); }
    bool read_sec(uint32_t lba) { return dev_->read(lba, 1, sec_); }
    bool write_sec(uint32_t lba) { return dev_->write(lba, 1, sec_); }

    int walk_dir(uint32_t dir, WalkFn fn, void* ctx);
    int find_in_dir(uint32_t dir, const char* name, int len, RawEntry* out, Slot* slot);
    int lookup(const char* path, RawEntry* out, Slot* slot);
    int split_parent(const char* path, uint32_t* parent, char name83[11], bool* exists, RawEntry* existing, Slot* slot);
    int add_entry(uint32_t dir, const RawEntry& e);
    int write_slot(Slot s, const RawEntry& e);
    int delete_entry(uint32_t dir, const char name83[11]);

    BlockDevice* dev_;
    int bits_ = 0;
    uint32_t spc_ = 0, nfats_ = 0, fat_lba_ = 0, fat_sectors_ = 0;
    uint32_t root_lba_ = 0, root_sectors_ = 0, root_cluster_ = 0, data_lba_ = 0;
    uint32_t clusters_ = 0, fsinfo_lba_ = 0;
    uint32_t next_free_ = 2, free_cached_ = 0xFFFFFFFF;
    bool fsinfo_dirty_ = false;
    char label_[12] = {};

    static constexpr int CACHE = 8;
    struct CacheLine { uint32_t index; bool valid, dirty; uint32_t age; uint8_t data[512]; };
    CacheLine cache_[CACHE] = {};
    uint32_t clock_ = 0;
    uint8_t sec_[512] __attribute__((aligned(16)));
};
