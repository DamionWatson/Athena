#pragma once
#include "vfs.h"
#include "../block/blockdev.h"

// NTFS: reads directories (B+tree index), resident and non-resident files,
// fragmented files, sparse files, attribute lists. Compressed and encrypted
// files are reported as unsupported.
//
// Writing is limited to replacing the contents of existing files (growing or
// shrinking them; clusters come from $Bitmap). New files, folders, deletes and
// renames are refused. The volume is mounted read-only when Windows did not
// shut it down cleanly: hibernated (hiberfil.sys), Fast Startup or a crash
// ($LogFile not clean), or the dirty flag set in $Volume.
class NtfsFs : public fs::FileSystem {
public:
    static NtfsFs* probe(BlockDevice* dev);
    ~NtfsFs() override;
    const char* type() const override { return "NTFS"; }
    bool read_only() const override { return !writable_; }
    bool can_create() const override { return false; }
    int write_file(const char* path, const void* data, uint32_t size) override;
    int mkdir(const char*) override { return writable_ ? fs::ERR_EXISTING_ONLY : fs::ERR_READ_ONLY; }
    int remove(const char*) override { return writable_ ? fs::ERR_EXISTING_ONLY : fs::ERR_READ_ONLY; }
    int rename(const char*, const char*) override { return writable_ ? fs::ERR_EXISTING_ONLY : fs::ERR_READ_ONLY; }
    int info(fs::Info* out) override;
    int stat(const char* path, fs::DirEntry* out) override;
    int list(const char* path, fs::ListFn fn, void* ctx) override;
    int read_file(const char* path, char** data, uint32_t* size) override;

    struct Run { uint64_t vcn, lcn, len; bool sparse; };
    struct Stream {
        bool found = false, resident = false;
        uint16_t flags = 0;
        uint64_t size = 0;
        uint8_t* data = nullptr;      // resident value (owned)
        Run* runs = nullptr;          // non-resident runs (owned)
        int nruns = 0, cap = 0;
        void clear();
    };

private:
    explicit NtfsFs(BlockDevice* dev) : dev_(dev) {}
    bool mount();
    bool read_bytes_lcn(uint64_t lcn, uint64_t offset, uint32_t len, void* out);
    bool read_stream(const Stream& s, uint64_t offset, uint32_t len, void* out);
    bool read_record(uint64_t n, uint8_t* buf);
    bool get_attr(uint64_t rec, uint32_t type, const char* name, Stream* out);
    int lookup(const char* path, uint64_t* rec, fs::DirEntry* info, uint64_t* parent = nullptr);
    void check_safe();
    bool write_bytes_lcn(uint64_t lcn, uint64_t offset, uint32_t len, const void* in);
    bool write_stream(const Stream& s, uint64_t offset, uint32_t len, const void* in);
    bool write_record(uint64_t n, uint8_t* buf);
    bool bitmap_set(uint64_t lcn, uint64_t count, bool used);
    int alloc_clusters(uint64_t n, uint64_t hint, Stream* out);
    void update_index(uint64_t dir, uint64_t rec, uint64_t size, uint64_t alloc, uint64_t now);
    using EntryFn = bool (*)(uint64_t rec, const uint8_t* fname_attr, void* ctx);
    int walk_index(uint64_t dir_rec, EntryFn fn, void* ctx);

    BlockDevice* dev_;
    uint32_t spc_ = 0, cluster_bytes_ = 0, record_size_ = 0, index_size_ = 0;
    uint64_t total_sectors_ = 0, mft_lcn_ = 0;
    Stream mft_;
    uint32_t free_kb_ = 0xFFFFFFFF;
    bool writable_ = false;
    const char* note_ = nullptr;
    Stream bitmap_;                   // $Bitmap's $DATA, when writable
    char label_[33] = {};
};
