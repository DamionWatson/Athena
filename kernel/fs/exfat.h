#pragma once
#include "vfs.h"
#include "../block/blockdev.h"

// exFAT, read and write: long file names, subdirectories, contiguous
// ("NoFatChain") and FAT-chained files, allocation bitmap, up-case table.
// Volumes with two FATs (TexFAT) or sectors other than 512 bytes are mounted
// read-only.
class ExfatFs : public fs::FileSystem {
public:
    static ExfatFs* probe(BlockDevice* dev);
    // Creates an empty exFAT file system on `dev`. Returns an fs::Error.
    static int format(BlockDevice* dev, const char* label);

    ~ExfatFs() override;
    const char* type() const override { return "exFAT"; }
    bool read_only() const override { return ro_; }
    int info(fs::Info* out) override;
    int stat(const char* path, fs::DirEntry* out) override;
    int list(const char* path, fs::ListFn fn, void* ctx) override;
    int read_file(const char* path, char** data, uint32_t* size) override;
    int write_file(const char* path, const void* data, uint32_t size) override;
    int mkdir(const char* path) override;
    int remove(const char* path) override;
    int rename(const char* from, const char* to) override;

    static constexpr int MAX_SET = 20;        // file + stream + 18 name entries (255 chars)
    struct Pos { uint32_t lba; uint16_t off; };
    struct Chain { uint32_t first; uint64_t size; bool contiguous; };
    struct Set {                              // one file's directory entry set
        uint8_t e[MAX_SET][32];
        Pos pos[MAX_SET];
        int count;
        uint16_t name[256];
        int name_len;
        bool is_dir() const { return e[0][4] & 0x10; }
        Chain chain() const;
    };
    struct Dir {                              // a directory and where its own size is stored
        Chain ch;
        bool root;
        Set self;                             // valid when !root
    };

private:
    explicit ExfatFs(BlockDevice* dev) : dev_(dev) {}
    bool mount();

    // sectors and clusters
    bool sec_load(uint32_t lba);
    uint32_t cluster_lba(uint32_t c) const { return heap_lba_ + (c - 2) * spc_; }
    bool valid_cluster(uint32_t c) const { return c >= 2 && c < clusters_ + 2; }
    uint32_t fat_get(uint32_t c);
    bool fat_set(uint32_t c, uint32_t v);
    bool fat_flush();
    bool nth_cluster(const Chain& ch, uint32_t n, uint32_t* out);
    bool read_chain(const Chain& ch, uint64_t len, uint8_t* out);

    // allocation bitmap (held in memory)
    bool bit(uint32_t c) const { return bitmap_[(c - 2) / 8] & (1 << ((c - 2) % 8)); }
    void set_bit(uint32_t c, bool used);
    bool bitmap_flush();
    int alloc(uint32_t n, Chain* out, bool zero);
    void free_chain(const Chain& ch);
    int write_data(const void* data, uint32_t size, Chain* out);
    int flush();

    // directories
    bool entry_pos(const Chain& dir, uint64_t index, Pos* out);
    bool read_entry(Pos p, uint8_t* out);
    bool write_entry(Pos p, const uint8_t* e);
    template <typename Fn> int walk(const Chain& dir, Fn fn);
    int find_in(const Dir& dir, const char* name, int len, Set* out);
    int resolve_dir(const char* path, int len, Dir* out);
    int find(const char* path, Dir* parent, Set* out);
    int split(const char* path, Dir* parent, const char** name, int* len);
    int insert(Dir* dir, Set* set);
    int extend_dir(Dir* dir);
    int store_set(Set* set);
    int erase_set(const Set& set);
    uint16_t up(uint16_t c) const { return upcase_ ? upcase_[c] : (c >= 'a' && c <= 'z' ? c - 32 : c); }
    void make_set(Set* s, const char* name, int len, uint16_t attr);
    void finish_set(Set* s);
    bool name_matches(const Set& s, const char* name, int len) const;
    void to_dirent(const Set& s, fs::DirEntry* out) const;

    BlockDevice* dev_;
    bool ro_ = false;
    uint32_t spc_ = 0, cluster_bytes_ = 0, fat_lba_ = 0, heap_lba_ = 0, clusters_ = 0, root_cluster_ = 0;
    uint64_t root_size_ = 0;
    uint16_t* upcase_ = nullptr;              // 65536 entries
    uint8_t* bitmap_ = nullptr;
    uint32_t bitmap_bytes_ = 0, free_ = 0, next_free_ = 2;
    Chain bitmap_chain_ = {};
    uint32_t dirty_lo_ = 0xFFFFFFFF, dirty_hi_ = 0;   // bitmap byte range to write back
    char label_[12] = {};

    uint32_t sec_lba_ = 0xFFFFFFFF;
    uint8_t sec_[512] __attribute__((aligned(16)));
    uint32_t fat_sec_lba_ = 0xFFFFFFFF;
    bool fat_dirty_ = false;
    uint8_t fat_sec_[512] __attribute__((aligned(16)));
    // last cluster lookup, so walking a FAT chain in order stays linear
    uint32_t walk_first_ = 0, walk_n_ = 0, walk_c_ = 0;
};
