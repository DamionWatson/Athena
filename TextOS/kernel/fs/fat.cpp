#include "fat.h"
#include "path.h"
#include "../drivers/rtc.h"
#include "../drivers/timer.h"
#include "../lib/string.h"

struct __attribute__((packed)) FatFs::RawEntry {
    char name[11];
    uint8_t attr, nt_case, ctime_tenth;
    uint16_t ctime, cdate, adate, cluster_hi, mtime, mdate, cluster_lo;
    uint32_t size;
};
static_assert(sizeof(FatFs::RawEntry) == 32, "FAT directory entry must be 32 bytes");

namespace {

using RawEntry = FatFs::RawEntry;
using Slot = FatFs::Slot;

constexpr uint32_t SECTOR = 512;
constexpr uint8_t ATTR_READONLY = 0x01, ATTR_VOLUME = 0x08, ATTR_DIR = 0x10, ATTR_ARCHIVE = 0x20, ATTR_LFN = 0x0F;
constexpr uint8_t DELETED = 0xE5;
const uint8_t zero_sector[SECTOR] __attribute__((aligned(16))) = {};

inline RawEntry* slots(uint8_t* s) { return reinterpret_cast<RawEntry*>(s); }
inline uint32_t first_cluster(const RawEntry& e) { return e.cluster_lo | (static_cast<uint32_t>(e.cluster_hi) << 16); }
inline void set_cluster(RawEntry& e, uint32_t c) {
    e.cluster_lo = static_cast<uint16_t>(c);
    e.cluster_hi = static_cast<uint16_t>(c >> 16);
}
inline uint16_t rd16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
inline uint32_t rd32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24); }
inline void wr16(uint8_t* p, uint16_t v) { p[0] = static_cast<uint8_t>(v); p[1] = static_cast<uint8_t>(v >> 8); }
inline void wr32(uint8_t* p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i)); }

char upper(char c) { return (c >= 'a' && c <= 'z') ? static_cast<char>(c - 32) : c; }
char lower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c; }

bool valid_char(char c) {
    if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return true;
    for (const char* p = "!#$%&'()-@^_`{}~"; *p; ++p) if (*p == c) return true;
    return false;
}

// "readme.txt" -> "README  TXT"
bool to_83(const char* name, int len, char out[11]) {
    memset(out, ' ', 11);
    int i = 0, n = 0;
    for (; i < len && name[i] != '.'; ++i) {
        char c = upper(name[i]);
        if (n >= 8 || !valid_char(c)) return false;
        out[n++] = c;
    }
    if (n == 0) return false;
    if (i < len) {
        ++i;
        int e = 0;
        for (; i < len; ++i) {
            char c = upper(name[i]);
            if (e >= 3 || !valid_char(c)) return false;
            out[8 + e++] = c;
        }
    }
    return true;
}

void from_83(const RawEntry& r, char* out) {
    int n = 0;
    bool lower_base = r.nt_case & 0x08, lower_ext = r.nt_case & 0x10;
    (void)lower_base; (void)lower_ext;    // TextOS shows plain 8.3 names in lower case
    for (int i = 0; i < 8 && r.name[i] != ' '; ++i) out[n++] = lower(r.name[i]);
    if (r.name[8] != ' ') {
        out[n++] = '.';
        for (int i = 8; i < 11 && r.name[i] != ' '; ++i) out[n++] = lower(r.name[i]);
    }
    out[n] = 0;
    if (static_cast<uint8_t>(out[0]) == 0x05) out[0] = static_cast<char>(0xE5);   // Kanji escape
}

bool same_nocase(const char* a, const char* b, int blen) {
    int i = 0;
    for (; i < blen; ++i) if (!a[i] || lower(a[i]) != lower(b[i])) return false;
    return a[i] == 0;
}

uint8_t lfn_checksum(const char name[11]) {
    uint8_t sum = 0;
    for (int i = 0; i < 11; ++i) sum = static_cast<uint8_t>(((sum & 1) << 7) + (sum >> 1) + static_cast<uint8_t>(name[i]));
    return sum;
}

struct Stamp { uint16_t date, time; };
Stamp stamp() {
    rtc::DateTime t = rtc::now();
    uint16_t y = t.year < 1980 ? 0 : static_cast<uint16_t>(t.year - 1980);
    return {static_cast<uint16_t>((y << 9) | (t.month << 5) | t.day),
            static_cast<uint16_t>((t.hour << 11) | (t.minute << 5) | (t.second / 2))};
}

void to_dirent(const RawEntry& r, const char* long_name, fs::DirEntry* out) {
    if (long_name) { strncpy(out->name, long_name, fs::NAME_MAX - 1); out->name[fs::NAME_MAX - 1] = 0; }
    else from_83(r, out->name);
    out->is_dir = r.attr & ATTR_DIR;
    out->size = r.size;
    out->year = static_cast<uint16_t>(1980 + (r.mdate >> 9));
    out->month = (r.mdate >> 5) & 0x0F;
    out->day = r.mdate & 0x1F;
    out->hour = r.mtime >> 11;
    out->minute = (r.mtime >> 5) & 0x3F;
}

inline bool is_live(const RawEntry* e) {
    uint8_t first = static_cast<uint8_t>(e->name[0]);
    return first != 0 && first != DELETED && e->attr != ATTR_LFN && !(e->attr & ATTR_VOLUME);
}
inline bool is_dot(const RawEntry* e) { return e->name[0] == '.'; }

// ---- walk callbacks ----
struct FindCtx { const char* name; int len; RawEntry entry; Slot slot; bool found; };
bool find_cb(RawEntry* e, Slot s, bool*, const char* long_name, void* c) {
    auto* ctx = static_cast<FindCtx*>(c);
    if (e->name[0] == 0) return false;
    if (!is_live(e)) return true;
    char short_name[13];
    from_83(*e, short_name);
    if ((long_name && same_nocase(long_name, ctx->name, ctx->len)) || same_nocase(short_name, ctx->name, ctx->len)) {
        ctx->entry = *e; ctx->slot = s; ctx->found = true;
        return false;
    }
    return true;
}

bool free_slot_cb(RawEntry* e, Slot s, bool*, const char*, void* c) {
    uint8_t first = static_cast<uint8_t>(e->name[0]);
    if (first != 0 && first != DELETED) return true;
    *static_cast<Slot*>(c) = s;
    return false;
}

struct DeleteCtx { const char* name83; Slot lfn[20]; int nlfn; bool done; };
bool delete_cb(RawEntry* e, Slot s, bool* dirty, const char*, void* c) {
    auto* ctx = static_cast<DeleteCtx*>(c);
    if (e->name[0] == 0) return false;
    if (static_cast<uint8_t>(e->name[0]) != DELETED && e->attr == ATTR_LFN) {
        if (ctx->nlfn < 20) ctx->lfn[ctx->nlfn++] = s;
        return true;
    }
    if (is_live(e) && !memcmp(e->name, ctx->name83, 11)) {
        e->name[0] = static_cast<char>(DELETED);
        *dirty = true;
        ctx->done = true;
        return false;
    }
    ctx->nlfn = 0;
    return true;
}

bool empty_cb(RawEntry* e, Slot, bool*, const char*, void* c) {
    if (e->name[0] == 0) return false;
    if (!is_live(e) || is_dot(e)) return true;
    *static_cast<bool*>(c) = false;
    return false;
}

struct ListCtx { fs::ListFn fn; void* user; fs::DirEntry* d; };
bool list_cb(RawEntry* e, Slot, bool*, const char* long_name, void* c) {
    auto* ctx = static_cast<ListCtx*>(c);
    if (e->name[0] == 0) return false;
    if (!is_live(e) || is_dot(e)) return true;
    to_dirent(*e, long_name, ctx->d);
    return ctx->fn(*ctx->d, ctx->user);
}

} // namespace

// ======================= mounting =======================

FatFs* FatFs::probe(BlockDevice* dev) {
    auto* f = new FatFs(dev);
    if (!f) return nullptr;
    if (!f->mount()) { delete f; return nullptr; }
    return f;
}

bool FatFs::mount() {
    if (!read_sec(0) || sec_[510] != 0x55 || sec_[511] != 0xAA) return false;
    if (!memcmp(sec_ + 3, "NTFS    ", 8) || !memcmp(sec_ + 3, "EXFAT   ", 8)) return false;
    uint16_t bps = rd16(sec_ + 11);
    spc_ = sec_[13];
    uint32_t reserved = rd16(sec_ + 14);
    nfats_ = sec_[16];
    uint32_t root_entries = rd16(sec_ + 17);
    uint32_t total = rd16(sec_ + 19);
    if (!total) total = rd32(sec_ + 32);
    fat_sectors_ = rd16(sec_ + 22);
    if (!fat_sectors_) fat_sectors_ = rd32(sec_ + 36);
    if (bps != SECTOR || !spc_ || (spc_ & (spc_ - 1)) || !reserved || !nfats_ || nfats_ > 4 || !fat_sectors_) return false;
    if (total > dev_->sectors) total = dev_->sectors;

    fat_lba_ = reserved;
    root_lba_ = fat_lba_ + nfats_ * fat_sectors_;
    root_sectors_ = (root_entries * 32 + SECTOR - 1) / SECTOR;
    data_lba_ = root_lba_ + root_sectors_;
    if (data_lba_ >= total) return false;
    clusters_ = (total - data_lba_) / spc_;
    bits_ = clusters_ < 4085 ? 12 : clusters_ < 65525 ? 16 : 32;
    if (bits_ == 32) {
        if (root_entries != 0) return false;
        root_cluster_ = rd32(sec_ + 44);
        fsinfo_lba_ = rd16(sec_ + 48);
        memcpy(label_, sec_ + 71, 11);
        if (root_cluster_ < 2 || root_cluster_ >= clusters_ + 2) return false;
    } else {
        if (root_entries == 0) return false;
        memcpy(label_, sec_ + 43, 11);
    }
    // Check the FAT's media descriptor entry.
    uint8_t* f0 = fat_sector(0);
    if (!f0 || f0[0] < 0xF0) return false;
    label_[11] = 0;
    for (int i = 10; i >= 0 && (label_[i] == ' ' || !label_[i]); --i) label_[i] = 0;
    // Prefer the label stored in the root directory (what Windows shows).
    struct LabelCtx { char* out; };
    LabelCtx lc{label_};
    walk_dir(root_dir(), [](RawEntry* e, Slot, bool*, const char*, void* c) -> bool {
        if (e->name[0] == 0) return false;
        if (static_cast<uint8_t>(e->name[0]) == DELETED || e->attr == ATTR_LFN || !(e->attr & ATTR_VOLUME)) return true;
        char* out = static_cast<LabelCtx*>(c)->out;
        memcpy(out, e->name, 11);
        out[11] = 0;
        for (int i = 10; i >= 0 && out[i] == ' '; --i) out[i] = 0;
        return false;
    }, &lc);
    return true;
}

FatFs::~FatFs() { fat_flush(); }

const char* FatFs::type() const { return bits_ == 12 ? "FAT12" : bits_ == 16 ? "FAT16" : "FAT32"; }

// ======================= FAT table =======================

uint8_t* FatFs::fat_sector(uint32_t index) {
    ++clock_;
    CacheLine* victim = &cache_[0];
    for (auto& l : cache_) {
        if (l.valid && l.index == index) { l.age = clock_; return l.data; }
        if (!l.valid || l.age < victim->age) victim = &l;
    }
    if (victim->valid && victim->dirty) {
        for (uint32_t f = 0; f < nfats_; ++f)
            if (!dev_->write(fat_lba_ + f * fat_sectors_ + victim->index, 1, victim->data)) return nullptr;
    }
    victim->valid = false;
    if (index >= fat_sectors_ || !dev_->read(fat_lba_ + index, 1, victim->data)) return nullptr;
    victim->valid = true;
    victim->dirty = false;
    victim->index = index;
    victim->age = clock_;
    return victim->data;
}

uint32_t FatFs::fat_get(uint32_t c) {
    if (bits_ == 12) {
        uint32_t off = c + c / 2;
        uint8_t* a = fat_sector(off / SECTOR);
        if (!a) return 0x0FFFFFF7;
        uint32_t lo = a[off % SECTOR];
        uint8_t* b = fat_sector((off + 1) / SECTOR);
        if (!b) return 0x0FFFFFF7;
        uint32_t v = lo | (b[(off + 1) % SECTOR] << 8);
        return (c & 1) ? v >> 4 : v & 0xFFF;
    }
    uint32_t off = c * (bits_ / 8);
    uint8_t* s = fat_sector(off / SECTOR);
    if (!s) return 0x0FFFFFF7;
    return bits_ == 16 ? rd16(s + off % SECTOR) : rd32(s + off % SECTOR) & 0x0FFFFFFF;
}

void FatFs::fat_set(uint32_t c, uint32_t v) {
    auto mark = [&](uint32_t index) {
        for (auto& l : cache_) if (l.valid && l.index == index) l.dirty = true;
    };
    if (bits_ == 12) {
        uint32_t off = c + c / 2;
        uint8_t* a = fat_sector(off / SECTOR);
        if (!a) return;
        uint8_t& lo = a[off % SECTOR];
        lo = (c & 1) ? static_cast<uint8_t>((lo & 0x0F) | ((v & 0x0F) << 4)) : static_cast<uint8_t>(v);
        mark(off / SECTOR);
        uint8_t* b = fat_sector((off + 1) / SECTOR);
        if (!b) return;
        uint8_t& hi = b[(off + 1) % SECTOR];
        hi = (c & 1) ? static_cast<uint8_t>(v >> 4) : static_cast<uint8_t>((hi & 0xF0) | ((v >> 8) & 0x0F));
        mark((off + 1) / SECTOR);
        return;
    }
    uint32_t off = c * (bits_ / 8);
    uint8_t* s = fat_sector(off / SECTOR);
    if (!s) return;
    if (bits_ == 16) wr16(s + off % SECTOR, static_cast<uint16_t>(v));
    else wr32(s + off % SECTOR, (rd32(s + off % SECTOR) & 0xF0000000) | (v & 0x0FFFFFFF));
    mark(off / SECTOR);
}

bool FatFs::fat_flush() {
    for (auto& l : cache_) {
        if (!l.valid || !l.dirty) continue;
        for (uint32_t f = 0; f < nfats_; ++f)
            if (!dev_->write(fat_lba_ + f * fat_sectors_ + l.index, 1, l.data)) return false;
        l.dirty = false;
    }
    return fsinfo_invalidate();
}

// On FAT32 the FSInfo sector caches the free-cluster count. Mark it unknown once
// we change the FAT so other systems recount instead of trusting a stale value.
bool FatFs::fsinfo_invalidate() {
    if (bits_ != 32 || fsinfo_dirty_ || !fsinfo_lba_ || fsinfo_lba_ >= fat_lba_) return true;
    uint8_t buf[SECTOR];
    if (!dev_->read(fsinfo_lba_, 1, buf)) return false;
    if (rd32(buf) != 0x41615252) { fsinfo_dirty_ = true; return true; }
    wr32(buf + 488, 0xFFFFFFFF);
    wr32(buf + 492, 0xFFFFFFFF);
    fsinfo_dirty_ = true;
    return dev_->write(fsinfo_lba_, 1, buf);
}

uint32_t FatFs::eoc() const { return bits_ == 12 ? 0xFFF : bits_ == 16 ? 0xFFFF : 0x0FFFFFFF; }

bool FatFs::is_end(uint32_t c) const { return c < 2 || c >= clusters_ + 2; }

uint32_t FatFs::alloc_cluster(bool zero) {
    for (uint32_t n = 0; n < clusters_; ++n) {
        uint32_t c = 2 + (next_free_ - 2 + n) % clusters_;
        if (fat_get(c) != 0) continue;
        fat_set(c, eoc());
        next_free_ = c + 1 < clusters_ + 2 ? c + 1 : 2;
        if (free_cached_ != 0xFFFFFFFF) --free_cached_;
        if (zero)
            for (uint32_t s = 0; s < spc_; ++s)
                if (!dev_->write(cluster_lba(c) + s, 1, zero_sector)) return 0;
        return c;
    }
    return 0;
}

void FatFs::free_chain(uint32_t c) {
    uint32_t guard = 0;
    while (!is_end(c) && guard++ <= clusters_) {
        uint32_t next = fat_get(c);
        fat_set(c, 0);
        if (free_cached_ != 0xFFFFFFFF) ++free_cached_;
        if (c < next_free_) next_free_ = c;
        c = next;
    }
}

uint32_t FatFs::free_count() {
    if (free_cached_ == 0xFFFFFFFF) {
        uint32_t n = 0;
        for (uint32_t c = 2; c < clusters_ + 2; ++c) n += fat_get(c) == 0;
        free_cached_ = n;
    }
    return free_cached_;
}

// ======================= directories =======================

int FatFs::walk_dir(uint32_t dir, WalkFn fn, void* ctx) {
    uint16_t lfn[260];
    int lfn_expect = 0;
    uint8_t lfn_sum = 0;
    bool lfn_ok = false;
    char long_name[fs::NAME_MAX];

    auto visit = [&](uint32_t lba) -> int {
        if (!read_sec(lba)) return fs::ERR_IO;
        for (uint16_t i = 0; i < SECTOR / 32; ++i) {
            RawEntry* e = &slots(sec_)[i];
            const char* name_arg = nullptr;
            uint8_t first = static_cast<uint8_t>(e->name[0]);
            if (first != 0 && first != DELETED && e->attr == ATTR_LFN) {
                const auto* raw = reinterpret_cast<const uint8_t*>(e);
                int ord = raw[0] & 0x1F;
                if (raw[0] & 0x40) {
                    memset(lfn, 0, sizeof(lfn));
                    lfn_expect = ord; lfn_sum = raw[13]; lfn_ok = ord >= 1 && ord <= 20;
                } else if (raw[13] != lfn_sum) {
                    lfn_ok = false;
                }
                if (lfn_ok && ord >= 1 && ord <= 20) {
                    static const int offs[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
                    for (int k = 0; k < 13; ++k) lfn[(ord - 1) * 13 + k] = rd16(raw + offs[k]);
                } else {
                    lfn_ok = false;
                }
            } else if (first != 0 && first != DELETED) {
                if (lfn_ok && lfn_expect && lfn_checksum(e->name) == lfn_sum) {
                    int n = 0;
                    for (; n < lfn_expect * 13 && n < fs::NAME_MAX - 1; ++n) {
                        uint16_t ch = lfn[n];
                        if (ch == 0 || ch == 0xFFFF) break;
                        long_name[n] = ch < 128 ? static_cast<char>(ch) : '?';
                    }
                    long_name[n] = 0;
                    if (n) name_arg = long_name;
                }
                lfn_ok = false;
            } else {
                lfn_ok = false;
            }
            bool dirty = false;
            bool go = fn(e, Slot{lba, i}, &dirty, name_arg, ctx);
            if (dirty && !write_sec(lba)) return fs::ERR_IO;
            if (!go) return 1;
        }
        return 0;
    };

    if (dir == 0 && bits_ != 32) {
        for (uint32_t s = 0; s < root_sectors_; ++s) {
            int r = visit(root_lba_ + s);
            if (r) return r;
        }
        return 0;
    }
    uint32_t guard = 0;
    for (uint32_t c = dir; !is_end(c) && guard++ <= clusters_; c = fat_get(c)) {
        for (uint32_t s = 0; s < spc_; ++s) {
            int r = visit(cluster_lba(c) + s);
            if (r) return r;
        }
    }
    return 0;
}

int FatFs::find_in_dir(uint32_t dir, const char* name, int len, RawEntry* out, Slot* slot) {
    FindCtx ctx{name, len, {}, {}, false};
    int r = walk_dir(dir, find_cb, &ctx);
    if (r < 0) return r;
    if (!ctx.found) return fs::ERR_NOT_FOUND;
    if (out) *out = ctx.entry;
    if (slot) *slot = ctx.slot;
    return fs::OK;
}

int FatFs::lookup(const char* p, RawEntry* out, Slot* slot) {
    if (p[0] != '/') return fs::ERR_INVALID;
    RawEntry cur{};
    memset(cur.name, ' ', 11);
    cur.attr = ATTR_DIR;
    set_cluster(cur, root_dir());
    Slot cur_slot{0, 0};
    const char* s = p;
    while (*s) {
        while (*s == '/') ++s;
        if (!*s) break;
        const char* comp = s;
        while (*s && *s != '/') ++s;
        if (!(cur.attr & ATTR_DIR)) return fs::ERR_NOT_DIR;
        int r = find_in_dir(dir_of(first_cluster(cur)), comp, static_cast<int>(s - comp), &cur, &cur_slot);
        if (r) return r;
    }
    if (out) *out = cur;
    if (slot) *slot = cur_slot;
    return fs::OK;
}

// Resolves the parent directory of `p` and looks for its last component.
// If it does not exist, `name83` gets the 8.3 form of the new name.
int FatFs::split_parent(const char* p, uint32_t* parent, char name83[11], bool* exists, RawEntry* existing, Slot* slot) {
    const char* base = path::basename(p);
    if (!*base) return fs::ERR_INVALID;
    char parent_path[path::MAX];
    int plen = static_cast<int>(base - p);
    if (plen >= path::MAX) return fs::ERR_INVALID;
    memcpy(parent_path, p, plen);
    parent_path[plen > 1 ? plen - 1 : plen] = 0;
    RawEntry dir;
    int r = lookup(parent_path, &dir, nullptr);
    if (r) return r;
    if (!(dir.attr & ATTR_DIR)) return fs::ERR_NOT_DIR;
    *parent = dir_of(first_cluster(dir));
    int blen = static_cast<int>(strlen(base));
    r = find_in_dir(*parent, base, blen, existing, slot);
    if (r == fs::OK) { *exists = true; memcpy(name83, existing->name, 11); return fs::OK; }
    if (r != fs::ERR_NOT_FOUND) return r;
    *exists = false;
    if (!to_83(base, blen, name83)) return fs::ERR_BAD_NAME;
    return fs::OK;
}

int FatFs::write_slot(Slot s, const RawEntry& e) {
    if (!read_sec(s.lba)) return fs::ERR_IO;
    slots(sec_)[s.index] = e;
    return write_sec(s.lba) ? fs::OK : fs::ERR_IO;
}

int FatFs::add_entry(uint32_t dir, const RawEntry& e) {
    Slot s{0, 0};
    int r = walk_dir(dir, free_slot_cb, &s);
    if (r < 0) return r;
    if (r == 0) {                                     // directory full
        if (dir == 0 && bits_ != 32) return fs::ERR_NO_SPACE;   // fixed-size root
        uint32_t last = dir, guard = 0;
        while (!is_end(fat_get(last)) && guard++ <= clusters_) last = fat_get(last);
        uint32_t c = alloc_cluster(true);
        if (!c) return fs::ERR_NO_SPACE;
        fat_set(last, c);
        s = Slot{cluster_lba(c), 0};
    }
    r = write_slot(s, e);
    if (r) return r;
    return fat_flush() ? fs::OK : fs::ERR_IO;
}

int FatFs::delete_entry(uint32_t dir, const char name83[11]) {
    DeleteCtx ctx{name83, {}, 0, false};
    int r = walk_dir(dir, delete_cb, &ctx);
    if (r < 0) return r;
    if (!ctx.done) return fs::ERR_NOT_FOUND;
    for (int i = 0; i < ctx.nlfn; ++i) {             // also delete its long-name entries
        if (!read_sec(ctx.lfn[i].lba)) return fs::ERR_IO;
        slots(sec_)[ctx.lfn[i].index].name[0] = static_cast<char>(DELETED);
        if (!write_sec(ctx.lfn[i].lba)) return fs::ERR_IO;
    }
    return fs::OK;
}

// ======================= public API =======================

int FatFs::info(fs::Info* out) {
    memset(out->label, 0, sizeof(out->label));
    memcpy(out->label, label_, 12);
    out->type = type();
    out->read_only = false;
    out->cluster_bytes = spc_ * SECTOR;
    out->total_kb = clusters_ / 2 * spc_ + (clusters_ % 2) * spc_ / 2;
    uint32_t f = free_count();
    out->free_kb = f / 2 * spc_ + (f % 2) * spc_ / 2;
    return fs::OK;
}

int FatFs::stat(const char* p, fs::DirEntry* out) {
    RawEntry e;
    int r = lookup(p, &e, nullptr);
    if (r) return r;
    to_dirent(e, nullptr, out);
    // Report the long name if the entry has one.
    const char* base = path::basename(p);
    if (*base) { strncpy(out->name, base, fs::NAME_MAX - 1); out->name[fs::NAME_MAX - 1] = 0; }
    else out->name[0] = 0;
    return fs::OK;
}

int FatFs::list(const char* p, fs::ListFn fn, void* user) {
    RawEntry dir;
    int r = lookup(p, &dir, nullptr);
    if (r) return r;
    if (!(dir.attr & ATTR_DIR)) return fs::ERR_NOT_DIR;
    fs::DirEntry* d = new fs::DirEntry;
    ListCtx ctx{fn, user, d};
    r = walk_dir(dir_of(first_cluster(dir)), list_cb, &ctx);
    delete d;
    return r < 0 ? r : fs::OK;
}

int FatFs::read_file(const char* p, char** data, uint32_t* size) {
    RawEntry e;
    int r = lookup(p, &e, nullptr);
    if (r) return r;
    if (e.attr & ATTR_DIR) return fs::ERR_IS_DIR;
    char* buf = new char[e.size + 1];
    if (!buf) return fs::ERR_NO_MEMORY;
    uint32_t done = 0, guard = 0;
    for (uint32_t c = first_cluster(e); done < e.size && !is_end(c) && guard++ <= clusters_; c = fat_get(c)) {
        uint32_t remaining = e.size - done;
        uint32_t whole = remaining / SECTOR;
        if (whole > spc_) whole = spc_;
        if (whole && !dev_->read(cluster_lba(c), whole, buf + done)) { delete[] buf; return fs::ERR_IO; }
        done += whole * SECTOR;
        if (whole < spc_ && done < e.size) {           // partial last sector
            if (!read_sec(cluster_lba(c) + whole)) { delete[] buf; return fs::ERR_IO; }
            memcpy(buf + done, sec_, e.size - done);
            done = e.size;
        }
    }
    buf[done] = 0;
    *data = buf;
    *size = done;
    return fs::OK;
}

int FatFs::write_file(const char* p, const void* data, uint32_t size) {
    uint32_t parent;
    char name[11];
    bool exists;
    RawEntry e;
    Slot slot;
    int r = split_parent(p, &parent, name, &exists, &e, &slot);
    if (r) return r;
    if (exists && (e.attr & ATTR_DIR)) return fs::ERR_IS_DIR;
    if (exists && (e.attr & ATTR_READONLY)) return fs::ERR_READ_ONLY;

    // Write the new data into a fresh chain first, so a full disk never loses the old file.
    const auto* src = static_cast<const uint8_t*>(data);
    uint32_t cb = spc_ * SECTOR;
    uint32_t needed = (size + cb - 1) / cb;
    uint32_t first = 0, prev = 0, done = 0;
    for (uint32_t i = 0; i < needed; ++i) {
        uint32_t c = alloc_cluster(false);
        if (!c) { free_chain(first); fat_flush(); return fs::ERR_NO_SPACE; }
        if (prev) fat_set(prev, c); else first = c;
        prev = c;
        uint32_t whole = (size - done) / SECTOR;
        if (whole > spc_) whole = spc_;
        if (whole && !dev_->write(cluster_lba(c), whole, src + done)) { free_chain(first); fat_flush(); return fs::ERR_IO; }
        done += whole * SECTOR;
        for (uint32_t s = whole; s < spc_; ++s) {      // tail of the cluster
            memset(sec_, 0, SECTOR);
            if (done < size) {
                uint32_t n = size - done;
                memcpy(sec_, src + done, n);
                done = size;
            }
            if (!write_sec(cluster_lba(c) + s)) { free_chain(first); fat_flush(); return fs::ERR_IO; }
        }
    }
    uint32_t old_chain = exists ? first_cluster(e) : 0;

    Stamp now = stamp();
    if (!exists) {
        memset(&e, 0, sizeof(e));
        memcpy(e.name, name, 11);
        e.cdate = e.adate = now.date;
        e.ctime = now.time;
    }
    e.attr = static_cast<uint8_t>((e.attr & ~ATTR_DIR) | ATTR_ARCHIVE);
    set_cluster(e, first);
    e.size = size;
    e.mdate = now.date;
    e.mtime = now.time;
    r = exists ? write_slot(slot, e) : add_entry(parent, e);
    if (r) { free_chain(first); fat_flush(); return r; }
    if (old_chain) free_chain(old_chain);
    return fat_flush() ? fs::OK : fs::ERR_IO;
}

int FatFs::mkdir(const char* p) {
    uint32_t parent;
    char name[11];
    bool exists;
    RawEntry e;
    Slot slot;
    int r = split_parent(p, &parent, name, &exists, &e, &slot);
    if (r) return r;
    if (exists) return fs::ERR_EXISTS;

    uint32_t c = alloc_cluster(true);
    if (!c) return fs::ERR_NO_SPACE;
    memset(&e, 0, sizeof(e));
    memcpy(e.name, name, 11);
    e.attr = ATTR_DIR;
    Stamp now = stamp();
    e.cdate = e.adate = e.mdate = now.date;
    e.ctime = e.mtime = now.time;
    set_cluster(e, c);

    memset(sec_, 0, SECTOR);                          // "." and ".."
    RawEntry* d = slots(sec_);
    d[0] = e; memset(d[0].name, ' ', 11); d[0].name[0] = '.';
    d[1] = e; memset(d[1].name, ' ', 11); d[1].name[0] = d[1].name[1] = '.';
    set_cluster(d[1], parent == root_dir() ? 0 : parent);
    if (!write_sec(cluster_lba(c))) return fs::ERR_IO;
    r = add_entry(parent, e);
    if (r) { free_chain(c); fat_flush(); }
    return r;
}

int FatFs::remove(const char* p) {
    uint32_t parent;
    char name[11];
    bool exists;
    RawEntry e;
    Slot slot;
    int r = split_parent(p, &parent, name, &exists, &e, &slot);
    if (r == fs::ERR_BAD_NAME) return fs::ERR_NOT_FOUND;
    if (r) return r;
    if (!exists) return fs::ERR_NOT_FOUND;
    if (e.attr & ATTR_DIR) {
        bool empty = true;
        r = walk_dir(first_cluster(e), empty_cb, &empty);
        if (r < 0) return r;
        if (!empty) return fs::ERR_NOT_EMPTY;
    }
    r = delete_entry(parent, name);
    if (r) return r;
    free_chain(first_cluster(e));
    return fat_flush() ? fs::OK : fs::ERR_IO;
}

int FatFs::rename(const char* from, const char* to) {
    uint32_t src_parent;
    char src_name[11];
    bool exists;
    RawEntry e;
    Slot slot;
    int r = split_parent(from, &src_parent, src_name, &exists, &e, &slot);
    if (r == fs::ERR_BAD_NAME) return fs::ERR_NOT_FOUND;
    if (r) return r;
    if (!exists) return fs::ERR_NOT_FOUND;

    char dest[path::MAX];
    strncpy(dest, to, path::MAX - 1);
    dest[path::MAX - 1] = 0;
    RawEntry target;
    if (lookup(dest, &target, nullptr) == fs::OK) {   // into an existing directory
        if (!(target.attr & ATTR_DIR)) return fs::ERR_EXISTS;
        if (!path::join(to, path::basename(from), dest)) return fs::ERR_INVALID;
    }
    if (e.attr & ATTR_DIR) {                          // not into itself
        size_t fl = strlen(from);
        if (!strncmp(dest, from, fl) && (dest[fl] == '/' || dest[fl] == 0)) return fs::ERR_INVALID;
    }
    uint32_t dst_parent;
    char dst_name[11];
    bool dst_exists;
    RawEntry dummy;
    Slot dslot;
    r = split_parent(dest, &dst_parent, dst_name, &dst_exists, &dummy, &dslot);
    if (r) return r;
    if (dst_exists) return fs::ERR_EXISTS;

    RawEntry moved = e;
    memcpy(moved.name, dst_name, 11);
    moved.nt_case = 0;
    r = add_entry(dst_parent, moved);
    if (r) return r;
    r = delete_entry(src_parent, src_name);
    if (r) return r;
    if ((e.attr & ATTR_DIR) && dst_parent != src_parent) {   // fix ".."
        uint32_t c = first_cluster(e);
        if (!read_sec(cluster_lba(c))) return fs::ERR_IO;
        set_cluster(slots(sec_)[1], dst_parent == root_dir() ? 0 : dst_parent);
        if (!write_sec(cluster_lba(c))) return fs::ERR_IO;
    }
    return fs::OK;
}

// ======================= formatting =======================

int FatFs::format(BlockDevice* dev, int bits, const char* label) {
    uint32_t total = dev->sectors;
    uint32_t reserved = bits == 32 ? 32 : 1;
    uint32_t nfats = 2;
    uint32_t root_entries = bits == 32 ? 0 : 512;
    uint32_t root_sectors = root_entries * 32 / SECTOR;
    uint32_t mb = total / 2048;

    // Cluster size: FAT32 follows the usual Windows defaults; FAT16 takes the
    // smallest cluster that keeps the count under the FAT16 limit.
    uint32_t spc;
    if (bits == 32) spc = mb <= 260 ? 1 : mb <= 8192 ? 8 : mb <= 16384 ? 16 : mb <= 32768 ? 32 : 64;
    else spc = 1;

    uint32_t fat_sectors = 0, clusters = 0;
    for (;;) {
        fat_sectors = 1;
        for (int iter = 0; iter < 32; ++iter) {
            uint32_t data = total - reserved - nfats * fat_sectors - root_sectors;
            clusters = data / spc;
            uint32_t need = ((clusters + 2) * (bits / 8) + SECTOR - 1) / SECTOR;
            if (need <= fat_sectors) break;
            fat_sectors = need;
        }
        if (bits == 16 && clusters >= 65525) {
            if (spc >= 128) return fs::ERR_TOO_BIG;          // FAT16 tops out near 4 GiB
            spc *= 2;
            continue;
        }
        break;
    }
    if (bits == 16 && clusters < 4085) return fs::ERR_NO_SPACE;      // too small for FAT16
    if (bits == 32 && clusters < 65525) return fs::ERR_NO_SPACE;     // too small for FAT32
    if (bits == 32 && clusters >= 0x0FFFFFF5) return fs::ERR_TOO_BIG;

    uint32_t data_lba = reserved + nfats * fat_sectors + root_sectors;
    uint32_t root_cluster = 2;

    // 1. Zero the metadata area (and the first data cluster for the FAT32 root).
    constexpr uint32_t CHUNK = 64;
    auto* zeros = new uint8_t[CHUNK * SECTOR];
    if (!zeros) return fs::ERR_NO_MEMORY;
    memset(zeros, 0, CHUNK * SECTOR);
    uint32_t end = data_lba + (bits == 32 ? spc : 0);
    for (uint32_t lba = 0; lba < end; lba += CHUNK) {
        uint32_t n = end - lba < CHUNK ? end - lba : CHUNK;
        if (!dev->write(lba, n, zeros)) { delete[] zeros; return fs::ERR_IO; }
    }
    bool ok = dev->write(total - 1, 1, zeros);        // drop any old NTFS backup boot sector
    delete[] zeros;
    if (!ok) return fs::ERR_IO;

    // 2. Boot sector.
    uint8_t bs[SECTOR] = {};
    bs[0] = 0xEB; bs[1] = bits == 32 ? 0x58 : 0x3C; bs[2] = 0x90;
    memcpy(bs + 3, "TEXTOS  ", 8);
    wr16(bs + 11, SECTOR);
    bs[13] = static_cast<uint8_t>(spc);
    wr16(bs + 14, static_cast<uint16_t>(reserved));
    bs[16] = static_cast<uint8_t>(nfats);
    wr16(bs + 17, static_cast<uint16_t>(root_entries));
    if (total < 0x10000 && bits != 32) wr16(bs + 19, static_cast<uint16_t>(total));
    else wr32(bs + 32, total);
    bs[21] = 0xF8;
    wr16(bs + 24, 63);
    wr16(bs + 26, 255);
    wr32(bs + 28, dev->offset());
    char lab[11];
    memset(lab, ' ', 11);
    for (int i = 0; i < 11 && label && label[i]; ++i) lab[i] = upper(label[i]);
    uint32_t serial = rtc::now().second * 0x01010101u ^ timer::ticks() * 2654435761u;
    uint8_t* ext;
    if (bits == 32) {
        wr32(bs + 36, fat_sectors);
        wr32(bs + 44, root_cluster);
        wr16(bs + 48, 1);                             // FSInfo sector
        wr16(bs + 50, 6);                             // backup boot sector
        ext = bs + 64;
        memcpy(bs + 82, "FAT32   ", 8);
    } else {
        wr16(bs + 22, static_cast<uint16_t>(fat_sectors));
        ext = bs + 36;
        memcpy(bs + 54, "FAT16   ", 8);
    }
    ext[0] = 0x80;
    ext[2] = 0x29;
    wr32(ext + 3, serial);
    memcpy(ext + 7, lab, 11);
    bs[bits == 32 ? 90 : 62] = 0xFA;                  // boot code: cli; hlt; jmp $-1
    bs[bits == 32 ? 91 : 63] = 0xF4;
    bs[bits == 32 ? 92 : 64] = 0xEB;
    bs[bits == 32 ? 93 : 65] = 0xFD;
    bs[510] = 0x55; bs[511] = 0xAA;
    if (!dev->write(0, 1, bs)) return fs::ERR_IO;

    if (bits == 32) {
        if (!dev->write(6, 1, bs)) return fs::ERR_IO;
        uint8_t fsi[SECTOR] = {};
        wr32(fsi, 0x41615252);
        wr32(fsi + 484, 0x61417272);
        wr32(fsi + 488, clusters - 1);                // cluster 2 holds the root directory
        wr32(fsi + 492, 3);
        wr32(fsi + 508, 0xAA550000);
        if (!dev->write(1, 1, fsi) || !dev->write(7, 1, fsi)) return fs::ERR_IO;
    }

    // 3. First FAT sector of each copy: media byte, end-of-chain, FAT32 root.
    uint8_t f0[SECTOR] = {};
    if (bits == 16) { wr16(f0, 0xFFF8); wr16(f0 + 2, 0xFFFF); }
    else { wr32(f0, 0x0FFFFFF8); wr32(f0 + 4, 0x0FFFFFFF); wr32(f0 + 8, 0x0FFFFFFF); }
    for (uint32_t f = 0; f < nfats; ++f)
        if (!dev->write(reserved + f * fat_sectors, 1, f0)) return fs::ERR_IO;

    // 4. Volume label entry in the root directory.
    if (label && label[0]) {
        uint8_t rs[SECTOR] = {};
        auto* v = reinterpret_cast<RawEntry*>(rs);
        memcpy(v->name, lab, 11);
        v->attr = ATTR_VOLUME;
        Stamp now = stamp();
        v->mdate = now.date;
        v->mtime = now.time;
        uint32_t root_lba = bits == 32 ? data_lba : reserved + nfats * fat_sectors;
        if (!dev->write(root_lba, 1, rs)) return fs::ERR_IO;
    }
    return fs::OK;
}
