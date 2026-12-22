#include "ntfs.h"
#include "../lib/string.h"
#include "../drivers/rtc.h"

namespace {

constexpr uint32_t SECTOR = 512;
constexpr uint32_t AT_ATTRIBUTE_LIST = 0x20, AT_FILE_NAME = 0x30, AT_VOLUME_NAME = 0x60, AT_DATA = 0x80,
                   AT_INDEX_ROOT = 0x90, AT_INDEX_ALLOCATION = 0xA0, AT_BITMAP = 0xB0, AT_END = 0xFFFFFFFF;
constexpr uint32_t AT_STANDARD_INFORMATION = 0x10, AT_VOLUME_INFORMATION = 0x70;
constexpr uint16_t ATTR_COMPRESSED = 0x0001, ATTR_ENCRYPTED = 0x4000, ATTR_SPARSE = 0x8000;
constexpr uint64_t ROOT_RECORD = 5, BITMAP_RECORD = 6, VOLUME_RECORD = 3, LOGFILE_RECORD = 2;
constexpr uint64_t REF_MASK = 0x0000FFFFFFFFFFFFull;

inline uint16_t rd16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
inline uint32_t rd32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24); }
inline uint64_t rd64(const uint8_t* p) { return rd32(p) | (static_cast<uint64_t>(rd32(p + 4)) << 32); }

char lower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c; }

// Applies the update sequence array ("fixups") of a FILE or INDX record.
bool fixup(uint8_t* rec, uint32_t size) {
    uint16_t usa_off = rd16(rec + 4), usa_count = rd16(rec + 6);
    if (usa_count == 0 || usa_off + usa_count * 2u > size || (usa_count - 1) * SECTOR > size) return false;
    const uint8_t* usa = rec + usa_off;
    for (uint16_t i = 1; i < usa_count; ++i) {
        uint8_t* end = rec + i * SECTOR - 2;
        if (end[0] != usa[0] || end[1] != usa[1]) return false;   // torn write
        end[0] = usa[i * 2];
        end[1] = usa[i * 2 + 1];
    }
    return true;
}

// UTF-16LE -> ASCII ('?' for anything else).
void utf16_to_ascii(const uint8_t* src, int chars, char* out, int out_size) {
    int n = 0;
    for (int i = 0; i < chars && n < out_size - 1; ++i) {
        uint16_t c = rd16(src + i * 2);
        out[n++] = c < 128 ? static_cast<char>(c) : '?';
    }
    out[n] = 0;
}

bool name_equals(const uint8_t* fname_attr, const char* name, int len) {
    int n = fname_attr[64];
    if (n != len) return false;
    for (int i = 0; i < n; ++i) {
        uint16_t c = rd16(fname_attr + 66 + i * 2);
        if (c >= 128 || lower(static_cast<char>(c)) != lower(name[i])) return false;
    }
    return true;
}

// FILETIME (100 ns ticks since 1601-01-01 UTC) -> calendar date/time.
void filetime_to(uint64_t ft, fs::DirEntry* out) {
    uint64_t secs = ft / 10000000ull;
    uint32_t days = static_cast<uint32_t>(secs / 86400ull);
    uint32_t rem = static_cast<uint32_t>(secs % 86400ull);
    out->hour = static_cast<uint8_t>(rem / 3600);
    out->minute = static_cast<uint8_t>((rem / 60) % 60);
    // days since 1601-01-01 -> days since 1970-01-01 (134774 days apart), then civil date
    int32_t z = static_cast<int32_t>(days) - 134774 + 719468;
    int32_t era = (z >= 0 ? z : z - 146096) / 146097;
    uint32_t doe = static_cast<uint32_t>(z - era * 146097);
    uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int32_t y = static_cast<int32_t>(yoe) + era * 400;
    uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    uint32_t mp = (5 * doy + 2) / 153;
    out->day = static_cast<uint8_t>(doy - (153 * mp + 2) / 5 + 1);
    out->month = static_cast<uint8_t>(mp < 10 ? mp + 3 : mp - 9);
    out->year = static_cast<uint16_t>(y + (out->month <= 2));
}

void fname_to_dirent(const uint8_t* fn, fs::DirEntry* out) {
    utf16_to_ascii(fn + 66, fn[64], out->name, fs::NAME_MAX);
    out->is_dir = rd32(fn + 56) & 0x10000000;
    uint64_t size = rd64(fn + 48);
    out->size = size > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(size);
    filetime_to(rd64(fn + 16), out);
}

// Decodes a runlist and appends it to the stream.
bool decode_runs(const uint8_t* p, const uint8_t* end, uint64_t start_vcn, NtfsFs::Stream* s) {
    uint64_t vcn = start_vcn;
    int64_t lcn = 0;
    while (p < end && *p) {
        int len_bytes = *p & 0x0F, off_bytes = *p >> 4;
        ++p;
        if (len_bytes == 0 || len_bytes > 8 || off_bytes > 8 || p + len_bytes + off_bytes > end) return false;
        uint64_t len = 0;
        for (int i = 0; i < len_bytes; ++i) len |= static_cast<uint64_t>(p[i]) << (8 * i);
        p += len_bytes;
        int64_t off = 0;
        if (off_bytes) {
            for (int i = 0; i < off_bytes; ++i) off |= static_cast<int64_t>(p[i]) << (8 * i);
            if (p[off_bytes - 1] & 0x80) off |= -(static_cast<int64_t>(1) << (8 * off_bytes));   // sign-extend
            p += off_bytes;
            lcn += off;
        }
        if (s->nruns == s->cap) {
            int cap = s->cap ? s->cap * 2 : 16;
            auto* runs = new NtfsFs::Run[cap];
            if (!runs) return false;
            if (s->runs) { memcpy(runs, s->runs, s->nruns * sizeof(NtfsFs::Run)); delete[] s->runs; }
            s->runs = runs;
            s->cap = cap;
        }
        s->runs[s->nruns++] = {vcn, static_cast<uint64_t>(lcn), len, off_bytes == 0};
        vcn += len;
    }
    return true;
}

// Iterates the attributes of a fixed-up FILE record.
template <typename Fn>
void for_each_attr(const uint8_t* rec, uint32_t rec_size, Fn fn) {
    uint32_t off = rd16(rec + 20);
    while (off + 16 <= rec_size) {
        const uint8_t* a = rec + off;
        uint32_t type = rd32(a), len = rd32(a + 4);
        if (type == AT_END || len < 16 || off + len > rec_size) return;
        if (!fn(a, len)) return;
        off += len;
    }
}

bool attr_name_is(const uint8_t* a, const char* name) {
    int n = a[9];
    if (!name || !*name) return n == 0;
    int want = static_cast<int>(strlen(name));
    if (n != want) return false;
    const uint8_t* p = a + rd16(a + 10);
    for (int i = 0; i < n; ++i) if (rd16(p + i * 2) != static_cast<uint8_t>(name[i])) return false;
    return true;
}

// Adds one attribute instance (resident value or runs) to a stream.
bool absorb_attr(const uint8_t* a, uint32_t len, NtfsFs::Stream* s) {
    if (!a[8]) {                                       // resident
        uint32_t vlen = rd32(a + 16);
        uint16_t voff = rd16(a + 20);
        if (voff + vlen > len) return false;
        s->resident = true;
        s->size = vlen;
        s->flags = rd16(a + 12);
        s->data = new uint8_t[vlen ? vlen : 1];
        memcpy(s->data, a + voff, vlen);
        s->found = true;
        return true;
    }
    uint64_t start_vcn = rd64(a + 16);
    if (start_vcn == 0) {                              // first extent carries the sizes
        s->size = rd64(a + 48);
        s->flags = rd16(a + 12);
    }
    s->found = true;
    return decode_runs(a + rd16(a + 32), a + len, start_vcn, s);
}

} // namespace

void NtfsFs::Stream::clear() {
    delete[] data; data = nullptr;
    delete[] runs; runs = nullptr;
    nruns = cap = 0; found = resident = false; size = 0; flags = 0;
}

NtfsFs* NtfsFs::probe(BlockDevice* dev) {
    auto* f = new NtfsFs(dev);
    if (!f) return nullptr;
    if (!f->mount()) { delete f; return nullptr; }
    return f;
}

NtfsFs::~NtfsFs() { mft_.clear(); bitmap_.clear(); }

bool NtfsFs::mount() {
    uint8_t bs[SECTOR];
    if (!dev_->read(0, 1, bs) || memcmp(bs + 3, "NTFS    ", 8) || bs[510] != 0x55 || bs[511] != 0xAA) return false;
    if (rd16(bs + 11) != SECTOR) return false;        // only 512-byte sectors
    uint8_t spc = bs[13];
    spc_ = spc <= 0x80 ? spc : 1u << (256 - spc);
    if (!spc_ || spc_ > 4096) return false;
    cluster_bytes_ = spc_ * SECTOR;
    total_sectors_ = rd64(bs + 40);
    mft_lcn_ = rd64(bs + 48);
    int8_t rec = static_cast<int8_t>(bs[64]), idx = static_cast<int8_t>(bs[68]);
    record_size_ = rec > 0 ? rec * cluster_bytes_ : 1u << (-rec);
    index_size_ = idx > 0 ? idx * cluster_bytes_ : 1u << (-idx);
    if (record_size_ < 1024 || record_size_ > 65536 || index_size_ < 512 || index_size_ > 65536) return false;

    // Bootstrap: record 0 ($MFT) sits at the start of the MFT; its $DATA says where the rest is.
    auto* r0 = new uint8_t[record_size_];
    bool ok = read_bytes_lcn(mft_lcn_, 0, record_size_, r0) && !memcmp(r0, "FILE", 4) && fixup(r0, record_size_);
    if (ok) {
        for_each_attr(r0, record_size_, [&](const uint8_t* a, uint32_t len) {
            if (rd32(a) == AT_DATA && attr_name_is(a, nullptr) && a[8]) absorb_attr(a, len, &mft_);
            return true;
        });
        ok = mft_.found && !mft_.resident && mft_.nruns > 0;
    }
    delete[] r0;
    if (!ok) return false;

    // Volume label from $Volume's $VOLUME_NAME.
    Stream vn;
    if (get_attr(VOLUME_RECORD, AT_VOLUME_NAME, nullptr, &vn) && vn.resident)
        utf16_to_ascii(vn.data, static_cast<int>(vn.size / 2), label_, sizeof(label_));
    vn.clear();
    // The root directory must be readable.
    uint8_t* root = new uint8_t[record_size_];
    ok = read_record(ROOT_RECORD, root) && (rd16(root + 22) & 0x02);
    delete[] root;
    if (ok) check_safe();
    return ok;
}

bool NtfsFs::read_bytes_lcn(uint64_t lcn, uint64_t offset, uint32_t len, void* out) {
    uint64_t byte = lcn * cluster_bytes_ + offset;
    uint64_t lba = byte / SECTOR;
    uint32_t head = static_cast<uint32_t>(byte % SECTOR);
    auto* dst = static_cast<uint8_t*>(out);
    uint8_t tmp[SECTOR];
    if (lba + (head + len + SECTOR - 1) / SECTOR > dev_->sectors) return false;
    if (head) {
        if (!dev_->read(static_cast<uint32_t>(lba), 1, tmp)) return false;
        uint32_t n = SECTOR - head < len ? SECTOR - head : len;
        memcpy(dst, tmp + head, n);
        dst += n; len -= n; ++lba;
    }
    uint32_t whole = len / SECTOR;
    if (whole && !dev_->read(static_cast<uint32_t>(lba), whole, dst)) return false;
    dst += whole * SECTOR; len -= whole * SECTOR; lba += whole;
    if (len) {
        if (!dev_->read(static_cast<uint32_t>(lba), 1, tmp)) return false;
        memcpy(dst, tmp, len);
    }
    return true;
}

bool NtfsFs::read_stream(const Stream& s, uint64_t offset, uint32_t len, void* out) {
    auto* dst = static_cast<uint8_t*>(out);
    if (s.resident) {
        if (offset + len > s.size) return false;
        memcpy(dst, s.data + offset, len);
        return true;
    }
    while (len) {
        uint64_t vcn = offset / cluster_bytes_;
        const Run* run = nullptr;
        for (int i = 0; i < s.nruns; ++i)
            if (vcn >= s.runs[i].vcn && vcn < s.runs[i].vcn + s.runs[i].len) { run = &s.runs[i]; break; }
        if (!run) return false;
        uint64_t run_end = (run->vcn + run->len) * cluster_bytes_;
        uint32_t n = run_end - offset < len ? static_cast<uint32_t>(run_end - offset) : len;
        uint64_t in_run = offset - run->vcn * cluster_bytes_;
        if (run->sparse) memset(dst, 0, n);
        else if (!read_bytes_lcn(run->lcn, in_run, n, dst)) return false;
        dst += n; offset += n; len -= n;
    }
    return true;
}

bool NtfsFs::read_record(uint64_t n, uint8_t* buf) {
    if (!read_stream(mft_, n * record_size_, record_size_, buf)) return false;
    if (memcmp(buf, "FILE", 4) || !fixup(buf, record_size_)) return false;
    return rd16(buf + 22) & 0x01;                      // in use
}

// Finds an attribute of a file, following $ATTRIBUTE_LIST into extension records.
bool NtfsFs::get_attr(uint64_t rec_no, uint32_t type, const char* name, Stream* out) {
    out->clear();
    uint8_t* rec = new uint8_t[record_size_];
    if (!read_record(rec_no, rec)) { delete[] rec; return false; }
    bool has_list = false;
    for_each_attr(rec, record_size_, [&](const uint8_t* a, uint32_t len) {
        if (rd32(a) == AT_ATTRIBUTE_LIST) has_list = true;
        if (rd32(a) == type && attr_name_is(a, name)) absorb_attr(a, len, out);
        return true;
    });
    if (!out->found && has_list) {
        Stream list;
        for_each_attr(rec, record_size_, [&](const uint8_t* a, uint32_t len) {
            if (rd32(a) == AT_ATTRIBUTE_LIST) absorb_attr(a, len, &list);
            return true;
        });
        uint32_t lsize = list.size > 0x100000 ? 0 : static_cast<uint32_t>(list.size);
        uint8_t* lbuf = lsize ? new uint8_t[lsize] : nullptr;
        if (lbuf && read_stream(list, 0, lsize, lbuf)) {
            uint8_t* ext = new uint8_t[record_size_];
            for (uint32_t off = 0; off + 26 <= lsize;) {
                const uint8_t* e = lbuf + off;
                uint16_t elen = rd16(e + 4);
                if (elen < 26) break;
                if (rd32(e) == type) {
                    // compare the entry's name
                    int nlen = e[6];
                    bool name_ok = (!name || !*name) ? nlen == 0 : nlen == static_cast<int>(strlen(name));
                    for (int i = 0; name_ok && i < nlen; ++i)
                        name_ok = rd16(e + e[7] + i * 2) == static_cast<uint8_t>(name[i]);
                    uint64_t ref = rd64(e + 16) & REF_MASK;
                    uint16_t id = rd16(e + 24);
                    if (name_ok && read_record(ref, ext)) {
                        for_each_attr(ext, record_size_, [&](const uint8_t* a, uint32_t len) {
                            if (rd32(a) == type && rd16(a + 14) == id) { absorb_attr(a, len, out); return false; }
                            return true;
                        });
                    }
                }
                off += elen;
            }
            delete[] ext;
        }
        delete[] lbuf;
        list.clear();
    }
    delete[] rec;
    return out->found;
}

// Calls fn for every live entry in a directory's $I30 index (root + allocation blocks).
int NtfsFs::walk_index(uint64_t dir_rec, EntryFn fn, void* ctx) {
    Stream root;
    if (!get_attr(dir_rec, AT_INDEX_ROOT, "$I30", &root) || !root.resident || root.size < 32) {
        root.clear();
        return fs::ERR_NOT_DIR;
    }
    auto walk_entries = [&](const uint8_t* hdr, uint32_t avail) -> int {   // returns 1 to stop
        uint32_t off = rd32(hdr), total = rd32(hdr + 4);
        if (total > avail) total = avail;
        while (off + 16 <= total) {
            const uint8_t* e = hdr + off;
            uint16_t elen = rd16(e + 8), klen = rd16(e + 10), flags = rd16(e + 12);
            if (flags & 0x02) break;                   // last entry
            if (elen < 16 || off + elen > total) break;
            if (klen >= 66) {
                const uint8_t* fn_attr = e + 16;
                uint64_t ref = rd64(e) & REF_MASK;
                if (fn_attr[65] != 2 && ref != dir_rec && ref >= 16)   // skip DOS names, ".", metafiles
                    if (!fn(ref, fn_attr, ctx)) return 1;
            }
            off += elen;
        }
        return 0;
    };

    int stop = walk_entries(root.data + 16, static_cast<uint32_t>(root.size - 16));
    bool large = root.data[16 + 12] & 0x01;
    root.clear();
    if (stop || !large) return fs::OK;

    Stream alloc, bitmap;
    int result = fs::OK;
    if (get_attr(dir_rec, AT_INDEX_ALLOCATION, "$I30", &alloc)) {
        get_attr(dir_rec, AT_BITMAP, "$I30", &bitmap);
        uint32_t bsize = bitmap.found && bitmap.size < 0x100000 ? static_cast<uint32_t>(bitmap.size) : 0;
        uint8_t* bits = bsize ? new uint8_t[bsize] : nullptr;
        if (bits && !read_stream(bitmap, 0, bsize, bits)) { delete[] bits; bits = nullptr; bsize = 0; }
        uint8_t* block = new uint8_t[index_size_];
        uint64_t blocks = alloc.size / index_size_;
        for (uint64_t b = 0; b < blocks; ++b) {
            if (bits && (b / 8 >= bsize || !(bits[b / 8] & (1 << (b % 8))))) continue;   // unused block
            if (!read_stream(alloc, b * index_size_, index_size_, block)) { result = fs::ERR_IO; break; }
            if (memcmp(block, "INDX", 4) || !fixup(block, index_size_)) continue;
            if (walk_entries(block + 24, index_size_ - 24)) break;
        }
        delete[] block;
        delete[] bits;
    }
    alloc.clear();
    bitmap.clear();
    return result;
}

namespace {
struct FindCtx { const char* name; int len; uint64_t rec; fs::DirEntry* info; bool found; };
bool find_cb(uint64_t rec, const uint8_t* fn_attr, void* c) {
    auto* ctx = static_cast<FindCtx*>(c);
    if (!name_equals(fn_attr, ctx->name, ctx->len)) return true;
    ctx->rec = rec;
    if (ctx->info) fname_to_dirent(fn_attr, ctx->info);
    ctx->found = true;
    return false;
}
struct ListCtx { fs::ListFn fn; void* user; fs::DirEntry* d; };
bool list_cb(uint64_t, const uint8_t* fn_attr, void* c) {
    auto* ctx = static_cast<ListCtx*>(c);
    fname_to_dirent(fn_attr, ctx->d);
    return ctx->fn(*ctx->d, ctx->user);
}
}

int NtfsFs::lookup(const char* p, uint64_t* rec, fs::DirEntry* info, uint64_t* parent) {
    uint64_t cur = ROOT_RECORD;
    if (parent) *parent = ROOT_RECORD;
    if (info) { memset(info, 0, sizeof(*info)); info->is_dir = true; }
    const char* s = p;
    while (*s) {
        while (*s == '/') ++s;
        if (!*s) break;
        const char* comp = s;
        while (*s && *s != '/') ++s;
        FindCtx ctx{comp, static_cast<int>(s - comp), 0, info, false};
        int r = walk_index(cur, find_cb, &ctx);
        if (r) return r;
        if (!ctx.found) return fs::ERR_NOT_FOUND;
        if (parent) *parent = cur;
        cur = ctx.rec;
    }
    *rec = cur;
    return fs::OK;
}

int NtfsFs::info(fs::Info* out) {
    memset(out->label, 0, sizeof(out->label));
    memcpy(out->label, label_, sizeof(label_) - 1);
    out->type = "NTFS";
    out->read_only = !writable_;
    out->note = note_;
    out->cluster_bytes = cluster_bytes_;
    out->total_kb = static_cast<uint32_t>(total_sectors_ / 2);
    if (free_kb_ == 0xFFFFFFFF) {                      // count zero bits in $Bitmap
        Stream bm;
        uint64_t clusters = total_sectors_ / spc_;
        if (get_attr(BITMAP_RECORD, AT_DATA, nullptr, &bm)) {
            constexpr uint32_t CHUNK = 16384;
            auto* buf = new uint8_t[CHUNK];
            uint64_t used = 0, bytes = (clusters + 7) / 8;
            for (uint64_t off = 0; off < bytes; off += CHUNK) {
                uint32_t n = bytes - off < CHUNK ? static_cast<uint32_t>(bytes - off) : CHUNK;
                if (!read_stream(bm, off, n, buf)) { used = clusters; break; }
                for (uint32_t i = 0; i < n; ++i) used += __builtin_popcount(buf[i]);
            }
            delete[] buf;
            uint64_t free_clusters = clusters > used ? clusters - used : 0;
            free_kb_ = static_cast<uint32_t>(free_clusters * cluster_bytes_ / 1024);
        } else {
            free_kb_ = 0;
        }
        bm.clear();
    }
    out->free_kb = free_kb_;
    return fs::OK;
}

int NtfsFs::stat(const char* p, fs::DirEntry* out) {
    uint64_t rec;
    int r = lookup(p, &rec, out);
    if (r) return r;
    if (!out->is_dir) {                                // exact size from $DATA
        Stream data;
        if (get_attr(rec, AT_DATA, nullptr, &data))
            out->size = data.size > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(data.size);
        data.clear();
    }
    return fs::OK;
}

int NtfsFs::list(const char* p, fs::ListFn fn, void* user) {
    uint64_t rec;
    fs::DirEntry* d = new fs::DirEntry;
    int r = lookup(p, &rec, d);
    if (r == fs::OK && !d->is_dir) r = fs::ERR_NOT_DIR;
    if (r == fs::OK) {
        ListCtx ctx{fn, user, d};
        r = walk_index(rec, list_cb, &ctx);
    }
    delete d;
    return r;
}

int NtfsFs::read_file(const char* p, char** data, uint32_t* size) {
    uint64_t rec;
    fs::DirEntry info;
    int r = lookup(p, &rec, &info);
    if (r) return r;
    if (info.is_dir) return fs::ERR_IS_DIR;
    Stream s;
    if (!get_attr(rec, AT_DATA, nullptr, &s)) { s.clear(); return fs::ERR_IO; }
    if (s.flags & (ATTR_COMPRESSED | ATTR_ENCRYPTED)) { s.clear(); return fs::ERR_UNSUPPORTED; }
    if (s.size > 0x7FFFFFFF) { s.clear(); return fs::ERR_TOO_BIG; }
    uint32_t n = static_cast<uint32_t>(s.size);
    char* buf = new char[n + 1];
    if (!buf) { s.clear(); return fs::ERR_NO_MEMORY; }
    bool ok = n == 0 || read_stream(s, 0, n, buf);
    s.clear();
    if (!ok) { delete[] buf; return fs::ERR_IO; }
    buf[n] = 0;
    *data = buf;
    *size = n;
    return fs::OK;
}

// ======================================================================= writing

namespace {

inline void wr16(uint8_t* p, uint16_t v) { p[0] = static_cast<uint8_t>(v); p[1] = static_cast<uint8_t>(v >> 8); }
inline void wr32(uint8_t* p, uint32_t v) { wr16(p, static_cast<uint16_t>(v)); wr16(p + 2, static_cast<uint16_t>(v >> 16)); }
inline void wr64(uint8_t* p, uint64_t v) { wr32(p, static_cast<uint32_t>(v)); wr32(p + 4, static_cast<uint32_t>(v >> 32)); }
inline uint32_t align8(uint32_t v) { return (v + 7) & ~7u; }

// Reverses fixup(): bumps the update sequence number and puts it at the end
// of every sector, saving the real bytes in the array. Call fixup() after the
// write to get the buffer back.
void protect(uint8_t* rec, uint32_t size) {
    uint16_t usa_off = rd16(rec + 4), usa_count = rd16(rec + 6);
    uint8_t* usa = rec + usa_off;
    uint16_t usn = static_cast<uint16_t>(rd16(usa) + 1);
    if (usn == 0 || usn == 0xFFFF) usn = 1;
    wr16(usa, usn);
    for (uint16_t i = 1; i < usa_count && i * SECTOR <= size; ++i) {
        uint8_t* end = rec + i * SECTOR - 2;
        usa[i * 2] = end[0];
        usa[i * 2 + 1] = end[1];
        wr16(end, usn);
    }
}

// Now as a FILETIME (the RTC keeps local time; TextOS has no time zone).
uint64_t filetime_now() {
    rtc::DateTime t = rtc::now();
    int32_t y = t.year - (t.month <= 2);
    int32_t era = (y >= 0 ? y : y - 399) / 400;
    uint32_t yoe = static_cast<uint32_t>(y - era * 400);
    uint32_t mp = t.month > 2 ? t.month - 3u : t.month + 9u;
    uint32_t doy = (153 * mp + 2) / 5 + t.day - 1;
    uint32_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = static_cast<int64_t>(era) * 146097 + doe - 719468 + 134774;   // since 1601-01-01
    uint64_t secs = static_cast<uint64_t>(days) * 86400 + t.hour * 3600u + t.minute * 60u + t.second;
    return secs * 10000000ull;
}

int signed_bytes(int64_t v) {
    int n = 1;
    while (n < 8 && !(v >= -(static_cast<int64_t>(1) << (8 * n - 1)) && v < (static_cast<int64_t>(1) << (8 * n - 1)))) ++n;
    return n;
}

// Encodes runs as NTFS mapping pairs. Returns the length (with the final 0), or 0 if it doesn't fit.
uint32_t encode_runs(const NtfsFs::Stream& s, uint8_t* out, uint32_t cap) {
    uint32_t n = 0;
    int64_t prev = 0;
    for (int i = 0; i < s.nruns; ++i) {
        int64_t len = static_cast<int64_t>(s.runs[i].len);
        int64_t delta = static_cast<int64_t>(s.runs[i].lcn) - prev;
        int lb = signed_bytes(len), ob = signed_bytes(delta);
        if (n + 1 + lb + ob + 1 > cap) return 0;
        out[n++] = static_cast<uint8_t>(lb | (ob << 4));
        for (int k = 0; k < lb; ++k) out[n++] = static_cast<uint8_t>(len >> (8 * k));
        for (int k = 0; k < ob; ++k) out[n++] = static_cast<uint8_t>(delta >> (8 * k));
        prev = static_cast<int64_t>(s.runs[i].lcn);
    }
    if (n + 1 > cap) return 0;
    out[n++] = 0;
    return n;
}

void add_run(NtfsFs::Stream* s, uint64_t lcn, uint64_t len) {
    uint64_t vcn = s->nruns ? s->runs[s->nruns - 1].vcn + s->runs[s->nruns - 1].len : 0;
    if (s->nruns && s->runs[s->nruns - 1].lcn + s->runs[s->nruns - 1].len == lcn) {
        s->runs[s->nruns - 1].len += len;            // continues the last run
        return;
    }
    if (s->nruns == s->cap) {
        int cap = s->cap ? s->cap * 2 : 16;
        auto* runs = new NtfsFs::Run[cap];
        if (s->runs) { memcpy(runs, s->runs, s->nruns * sizeof(NtfsFs::Run)); delete[] s->runs; }
        s->runs = runs;
        s->cap = cap;
    }
    s->runs[s->nruns++] = {vcn, lcn, len, false};
}

// Finds a named attribute in a fixed-up record; returns its offset or 0.
uint32_t find_attr(const uint8_t* rec, uint32_t rec_size, uint32_t type, const char* name) {
    uint32_t found = 0;
    for_each_attr(rec, rec_size, [&](const uint8_t* a, uint32_t) {
        if (rd32(a) == type && attr_name_is(a, name)) { found = static_cast<uint32_t>(a - rec); return false; }
        return true;
    });
    return found;
}

// Changes the length of the attribute at `off`, moving the ones after it.
void resize_attr(uint8_t* rec, uint32_t off, uint32_t new_len) {
    uint32_t used = rd32(rec + 24), old_len = rd32(rec + off + 4);
    memmove(rec + off + new_len, rec + off + old_len, used - (off + old_len));
    if (new_len < old_len) memset(rec + used - (old_len - new_len), 0, old_len - new_len);   // tidy the tail
    wr32(rec + 24, used - old_len + new_len);
    wr32(rec + off + 4, new_len);
}

uint8_t zeros[4096];

} // namespace

// Refuses writing unless Windows left the volume cleanly shut down.
void NtfsFs::check_safe() {
    writable_ = false;
    // $Volume: NTFS 3.x and not marked dirty.
    Stream vi;
    bool ok = get_attr(VOLUME_RECORD, AT_VOLUME_INFORMATION, nullptr, &vi) && vi.resident && vi.size >= 12;
    uint8_t major = ok ? vi.data[8] : 0;
    uint16_t vflags = ok ? rd16(vi.data + 10) : 0;
    vi.clear();
    if (!ok || major != 3) { note_ = "unknown NTFS version"; return; }
    if (vflags & 0x0001) { note_ = "marked dirty: run chkdsk in Windows"; return; }

    // $LogFile: empty (all 0xFF) or a restart area that says the volume is clean.
    Stream log;
    uint8_t* page = new uint8_t[4096];
    ok = get_attr(LOGFILE_RECORD, AT_DATA, nullptr, &log) && log.size >= 8192;
    bool clean = false, valid = false;
    int empties = 0;
    uint64_t best_lsn = 0;
    for (int k = 0; ok && k < 2; ++k) {               // two restart pages; the newer one counts
        if (!read_stream(log, k * 4096ull, 4096, page)) { ok = false; break; }
        bool empty = true;
        for (int i = 0; i < 4096 && empty; ++i) empty = page[i] == 0xFF;
        if (empty) { ++empties; continue; }
        if (memcmp(page, "RSTR", 4) || rd32(page + 16) != 4096 || !fixup(page, 4096)) continue;
        uint16_t ra_off = rd16(page + 24);
        if (ra_off + 16u > 4096) continue;
        const uint8_t* ra = page + ra_off;
        uint64_t lsn = rd64(ra);
        if (valid && lsn < best_lsn) continue;
        valid = true;
        best_lsn = lsn;
        clean = rd16(ra + 12) == 0xFFFF || (rd16(ra + 14) & 0x0002);
    }
    clean = empties == 2 || (valid && clean);
    delete[] page;
    log.clear();
    if (!ok || !clean) { note_ = "Windows did not shut down fully (Fast Startup or hibernation)"; return; }

    // hiberfil.sys: "hibr" means Windows is hibernated and will resume.
    uint64_t rec;
    fs::DirEntry d;
    if (lookup("/hiberfil.sys", &rec, &d) == fs::OK && !d.is_dir) {
        Stream h;
        uint8_t magic[4] = {};
        if (get_attr(rec, AT_DATA, nullptr, &h) && h.size >= 4) read_stream(h, 0, 4, magic);
        h.clear();
        if (!memcmp(magic, "hibr", 4) || !memcmp(magic, "HIBR", 4)) { note_ = "Windows is hibernated"; return; }
    }

    if (!get_attr(BITMAP_RECORD, AT_DATA, nullptr, &bitmap_) || bitmap_.resident) {
        bitmap_.clear();
        note_ = "no $Bitmap";
        return;
    }
    writable_ = true;
    note_ = "existing files only";
}

bool NtfsFs::write_bytes_lcn(uint64_t lcn, uint64_t offset, uint32_t len, const void* in) {
    uint64_t byte = lcn * cluster_bytes_ + offset;
    uint64_t lba = byte / SECTOR;
    uint32_t head = static_cast<uint32_t>(byte % SECTOR);
    auto* src = static_cast<const uint8_t*>(in);
    uint8_t tmp[SECTOR];
    if (lba + (head + len + SECTOR - 1) / SECTOR > dev_->sectors) return false;
    if (head) {
        uint32_t n = SECTOR - head < len ? SECTOR - head : len;
        if (!dev_->read(static_cast<uint32_t>(lba), 1, tmp)) return false;
        memcpy(tmp + head, src, n);
        if (!dev_->write(static_cast<uint32_t>(lba), 1, tmp)) return false;
        src += n; len -= n; ++lba;
    }
    while (len >= SECTOR) {
        uint32_t whole = len / SECTOR > 64 ? 64 : len / SECTOR;
        if (!dev_->write(static_cast<uint32_t>(lba), whole, src)) return false;
        src += whole * SECTOR; len -= whole * SECTOR; lba += whole;
    }
    if (len) {
        if (!dev_->read(static_cast<uint32_t>(lba), 1, tmp)) return false;
        memcpy(tmp, src, len);
        if (!dev_->write(static_cast<uint32_t>(lba), 1, tmp)) return false;
    }
    return true;
}

bool NtfsFs::write_stream(const Stream& s, uint64_t offset, uint32_t len, const void* in) {
    auto* src = static_cast<const uint8_t*>(in);
    if (s.resident) return false;
    while (len) {
        uint64_t vcn = offset / cluster_bytes_;
        const Run* run = nullptr;
        for (int i = 0; i < s.nruns; ++i)
            if (vcn >= s.runs[i].vcn && vcn < s.runs[i].vcn + s.runs[i].len) { run = &s.runs[i]; break; }
        if (!run || run->sparse) return false;
        uint64_t run_end = (run->vcn + run->len) * cluster_bytes_;
        uint32_t n = run_end - offset < len ? static_cast<uint32_t>(run_end - offset) : len;
        if (!write_bytes_lcn(run->lcn, offset - run->vcn * cluster_bytes_, n, src)) return false;
        src += n; offset += n; len -= n;
    }
    return true;
}

bool NtfsFs::write_record(uint64_t n, uint8_t* buf) {
    protect(buf, record_size_);
    bool ok = write_stream(mft_, n * record_size_, record_size_, buf);
    fixup(buf, record_size_);
    return ok;
}

bool NtfsFs::bitmap_set(uint64_t lcn, uint64_t count, bool used) {
    uint8_t chunk[SECTOR];
    while (count) {
        uint64_t byte = lcn / 8;
        uint64_t sec = byte / SECTOR * SECTOR;
        uint32_t n = static_cast<uint32_t>(bitmap_.size - sec < SECTOR ? bitmap_.size - sec : SECTOR);
        if (!read_stream(bitmap_, sec, n, chunk)) return false;
        while (count && lcn / 8 < sec + n) {
            uint8_t m = static_cast<uint8_t>(1 << (lcn % 8));
            uint8_t& b = chunk[lcn / 8 - sec];
            b = used ? (b | m) : (b & ~m);
            ++lcn; --count;
        }
        if (!write_stream(bitmap_, sec, n, chunk)) return false;
    }
    free_kb_ = 0xFFFFFFFF;
    return true;
}

// Allocates n clusters, preferring one run that starts at `hint`; marks them used.
int NtfsFs::alloc_clusters(uint64_t n, uint64_t hint, Stream* out) {
    uint64_t total = total_sectors_ / spc_;
    if (hint >= total) hint = 0;
    constexpr uint32_t CHUNK = 4096;
    auto* buf = new uint8_t[CHUNK];
    uint64_t got = 0, run_start = 0, run_len = 0;
    uint64_t buf_base = ~0ull;
    bool io_error = false;
    auto flush_run = [&]() {
        if (!run_len) return;
        add_run(out, run_start, run_len);
        got += run_len;
        run_len = 0;
    };
    for (uint64_t step = 0; step < total && got + run_len < n; ++step) {
        uint64_t c = (hint + step) % total;
        if (c == 0 && step) flush_run();                // wrapped around
        uint64_t byte = c / 8, base = byte / CHUNK * CHUNK;
        if (base != buf_base) {
            uint32_t len = static_cast<uint32_t>(bitmap_.size - base < CHUNK ? bitmap_.size - base : CHUNK);
            if (!read_stream(bitmap_, base, len, buf)) { io_error = true; break; }
            buf_base = base;
        }
        bool used = buf[byte - base] & (1 << (c % 8));
        if (used) { flush_run(); continue; }
        if (run_len && run_start + run_len != c) flush_run();
        if (!run_len) run_start = c;
        ++run_len;
    }
    flush_run();
    delete[] buf;
    if (io_error || got < n) { out->clear(); return io_error ? fs::ERR_IO : fs::ERR_NO_SPACE; }
    for (int i = 0; i < out->nruns; ++i)
        if (!bitmap_set(out->runs[i].lcn, out->runs[i].len, true)) return fs::ERR_IO;
    return fs::OK;
}

// Updates the size and time in a directory's index entries for one file.
void NtfsFs::update_index(uint64_t dir, uint64_t rec_no, uint64_t size, uint64_t alloc, uint64_t now) {
    auto patch = [&](uint8_t* hdr, uint32_t avail) {
        bool changed = false;
        uint32_t off = rd32(hdr), total = rd32(hdr + 4);
        if (total > avail) total = avail;
        while (off + 16 <= total) {
            uint8_t* e = hdr + off;
            uint16_t elen = rd16(e + 8), klen = rd16(e + 10), flags = rd16(e + 12);
            if (elen < 16 || off + elen > total) break;
            if (!(flags & 0x02) && klen >= 66 && (rd64(e) & REF_MASK) == rec_no) {
                uint8_t* fn = e + 16;
                wr64(fn + 16, now);
                wr64(fn + 24, now);
                wr64(fn + 32, now);
                wr64(fn + 40, alloc);
                wr64(fn + 48, size);
                changed = true;
            }
            if (flags & 0x02) break;
            off += elen;
        }
        return changed;
    };
    uint8_t* rec = new uint8_t[record_size_];
    bool large = false;
    if (read_record(dir, rec)) {
        uint32_t a = find_attr(rec, record_size_, AT_INDEX_ROOT, "$I30");
        if (a && !rec[a + 8]) {
            uint8_t* v = rec + a + rd16(rec + a + 20);
            uint32_t vlen = rd32(rec + a + 16);
            large = v[16 + 12] & 0x01;
            if (vlen > 32 && patch(v + 16, vlen - 16)) write_record(dir, rec);
        }
    }
    delete[] rec;
    if (!large) return;
    Stream alloc_s, bitmap;
    if (get_attr(dir, AT_INDEX_ALLOCATION, "$I30", &alloc_s)) {
        get_attr(dir, AT_BITMAP, "$I30", &bitmap);
        uint32_t bsize = bitmap.found && bitmap.size < 0x100000 ? static_cast<uint32_t>(bitmap.size) : 0;
        uint8_t* bits = bsize ? new uint8_t[bsize] : nullptr;
        if (bits && !read_stream(bitmap, 0, bsize, bits)) { delete[] bits; bits = nullptr; bsize = 0; }
        uint8_t* block = new uint8_t[index_size_];
        for (uint64_t b = 0; b < alloc_s.size / index_size_; ++b) {
            if (bits && (b / 8 >= bsize || !(bits[b / 8] & (1 << (b % 8))))) continue;
            if (!read_stream(alloc_s, b * index_size_, index_size_, block)) break;
            if (memcmp(block, "INDX", 4) || !fixup(block, index_size_)) continue;
            if (patch(block + 24, index_size_ - 24)) {
                protect(block, index_size_);
                write_stream(alloc_s, b * index_size_, index_size_, block);
            }
        }
        delete[] block;
        delete[] bits;
    }
    alloc_s.clear();
    bitmap.clear();
}

// Replaces the contents of an existing file.
int NtfsFs::write_file(const char* p, const void* data, uint32_t size) {
    if (!writable_) return fs::ERR_READ_ONLY;
    uint64_t rec_no, parent;
    fs::DirEntry info;
    int r = lookup(p, &rec_no, &info, &parent);
    if (r == fs::ERR_NOT_FOUND) {                      // a new file: is the folder there?
        uint64_t prec;
        fs::DirEntry pd;
        char dir[256];
        strncpy(dir, p, sizeof(dir) - 1);
        dir[sizeof(dir) - 1] = 0;
        char* slash = strrchr(dir, '/');
        if (slash) *slash = 0;
        return (lookup(dir, &prec, &pd) == fs::OK && pd.is_dir) ? fs::ERR_EXISTING_ONLY : fs::ERR_NOT_FOUND;
    }
    if (r) return r;
    if (info.is_dir) return fs::ERR_IS_DIR;
    if (rec_no < 16) return fs::ERR_READ_ONLY;

    uint8_t* rec = new uint8_t[record_size_];
    if (!read_record(rec_no, rec)) { delete[] rec; return fs::ERR_IO; }
    r = fs::OK;
    uint32_t off = rd64(rec + 32) == 0 ? find_attr(rec, record_size_, AT_DATA, nullptr) : 0;
    if (!off) r = fs::ERR_UNSUPPORTED;                 // $DATA lives in an extension record
    uint8_t* a = rec + off;
    if (r == fs::OK && (rd16(a + 12) & (ATTR_COMPRESSED | ATTR_ENCRYPTED | ATTR_SPARSE))) r = fs::ERR_UNSUPPORTED;

    uint32_t used = rd32(rec + 24), space = rd32(rec + 28);
    Stream runs;                                       // the file's clusters after the write
    Stream freed;                                      // clusters to give back afterwards
    Stream fresh;                                      // newly allocated (undone on failure)
    uint64_t n = (size + cluster_bytes_ - 1) / cluster_bytes_;
    bool resident = r == fs::OK && !a[8];
    bool make_nonres = false;

    if (r == fs::OK && resident) {
        uint32_t voff = rd16(a + 20);
        uint32_t new_len = align8(voff + size);
        if (used - rd32(a + 4) + new_len <= space) {   // still fits in the record
            resize_attr(rec, off, new_len);
            wr32(a + 16, size);
            memcpy(a + voff, data, size);
            memset(a + voff + size, 0, new_len - voff - size);
        } else {
            make_nonres = true;
        }
    }
    if (r == fs::OK && (make_nonres || !resident)) {
        uint64_t cur = 0, hint = mft_lcn_ + total_sectors_ / spc_ / 8;   // past the MFT zone
        if (!resident) {
            uint64_t alloc = rd64(a + 40);
            if (rd64(a + 16) != 0 || rd64(a + 24) + 1 != alloc / cluster_bytes_) r = fs::ERR_UNSUPPORTED;
            else if (!absorb_attr(a, rd32(a + 4), &runs)) r = fs::ERR_IO;
            for (int i = 0; r == fs::OK && i < runs.nruns; ++i) if (runs.runs[i].sparse) r = fs::ERR_UNSUPPORTED;
            cur = alloc / cluster_bytes_;
            if (runs.nruns) hint = runs.runs[runs.nruns - 1].lcn + runs.runs[runs.nruns - 1].len;
        }
        if (r == fs::OK && n > cur) {                  // grow
            r = alloc_clusters(n - cur, hint, &fresh);
            for (int i = 0; r == fs::OK && i < fresh.nruns; ++i) add_run(&runs, fresh.runs[i].lcn, fresh.runs[i].len);
        } else if (r == fs::OK && n < cur) {           // shrink: keep the first n clusters
            uint64_t keep = n;
            Stream kept;
            for (int i = 0; i < runs.nruns; ++i) {
                uint64_t take = runs.runs[i].len < keep ? runs.runs[i].len : keep;
                if (take) add_run(&kept, runs.runs[i].lcn, take);
                if (runs.runs[i].len > take) add_run(&freed, runs.runs[i].lcn + take, runs.runs[i].len - take);
                keep -= take;
            }
            runs.clear();
            runs = kept;
            kept.runs = nullptr;                       // now owned by `runs`
            kept.nruns = kept.cap = 0;
        }
        // contents, then zeros to the end of the last cluster
        if (r == fs::OK && size && !write_stream(runs, 0, size, data)) r = fs::ERR_IO;
        for (uint64_t pos = size; r == fs::OK && pos < n * cluster_bytes_;) {
            uint32_t k = n * cluster_bytes_ - pos < sizeof(zeros) ? static_cast<uint32_t>(n * cluster_bytes_ - pos) : sizeof(zeros);
            if (!write_stream(runs, pos, k, zeros)) r = fs::ERR_IO;
            pos += k;
        }
        // the new non-resident attribute
        uint8_t* attr = new uint8_t[record_size_];
        uint32_t hdr = resident ? 0x40 : rd16(a + 32);
        if (r == fs::OK) {
            memset(attr, 0, record_size_);
            if (resident) {
                wr32(attr, AT_DATA);
                attr[8] = 1;
                wr16(attr + 10, 0x40);
                wr16(attr + 14, rd16(a + 14));        // keep the attribute instance number
                wr16(attr + 32, 0x40);
            } else {
                memcpy(attr, a, hdr);
            }
            wr64(attr + 16, 0);
            wr64(attr + 24, n ? n - 1 : ~0ull);
            attr[34] = 0;
            wr64(attr + 40, n * cluster_bytes_);
            wr64(attr + 48, size);
            wr64(attr + 56, size);
            uint32_t mp = encode_runs(runs, attr + hdr, record_size_ - hdr);
            uint32_t new_len = align8(hdr + mp);
            wr32(attr + 4, new_len);
            if (!mp || used - rd32(a + 4) + new_len > space) r = fs::ERR_UNSUPPORTED;   // too fragmented
            else {
                resize_attr(rec, off, new_len);
                memcpy(rec + off, attr, new_len);
            }
        }
        delete[] attr;
    }

    uint64_t now = filetime_now();
    if (r == fs::OK) {                                 // $STANDARD_INFORMATION times and archive bit
        uint32_t si = find_attr(rec, record_size_, AT_STANDARD_INFORMATION, nullptr);
        if (si && !rec[si + 8] && rd32(rec + si + 16) >= 48) {
            uint8_t* v = rec + si + rd16(rec + si + 20);
            wr64(v + 8, now);
            wr64(v + 16, now);
            wr64(v + 24, now);
            wr32(v + 32, rd32(v + 32) | 0x20);
        }
        if (!write_record(rec_no, rec)) r = fs::ERR_IO;
    }
    if (r == fs::OK) {
        for (int i = 0; i < freed.nruns; ++i) bitmap_set(freed.runs[i].lcn, freed.runs[i].len, false);
        bool nonres = make_nonres || !resident;
        update_index(parent, rec_no, size, nonres ? n * cluster_bytes_ : align8(size), now);
    } else {
        for (int i = 0; i < fresh.nruns; ++i) bitmap_set(fresh.runs[i].lcn, fresh.runs[i].len, false);
    }
    runs.clear();
    freed.clear();
    fresh.clear();
    delete[] rec;
    return r;
}
