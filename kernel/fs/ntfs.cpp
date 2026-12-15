#include "ntfs.h"
#include "../lib/string.h"

namespace {

constexpr uint32_t SECTOR = 512;
constexpr uint32_t AT_ATTRIBUTE_LIST = 0x20, AT_FILE_NAME = 0x30, AT_VOLUME_NAME = 0x60, AT_DATA = 0x80,
                   AT_INDEX_ROOT = 0x90, AT_INDEX_ALLOCATION = 0xA0, AT_BITMAP = 0xB0, AT_END = 0xFFFFFFFF;
constexpr uint16_t ATTR_COMPRESSED = 0x0001, ATTR_ENCRYPTED = 0x4000;
constexpr uint64_t ROOT_RECORD = 5, BITMAP_RECORD = 6, VOLUME_RECORD = 3;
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

NtfsFs::~NtfsFs() { mft_.clear(); }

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

int NtfsFs::lookup(const char* p, uint64_t* rec, fs::DirEntry* info) {
    uint64_t cur = ROOT_RECORD;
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
        cur = ctx.rec;
    }
    *rec = cur;
    return fs::OK;
}

int NtfsFs::info(fs::Info* out) {
    memset(out->label, 0, sizeof(out->label));
    memcpy(out->label, label_, sizeof(label_) - 1);
    out->type = "NTFS";
    out->read_only = true;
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
