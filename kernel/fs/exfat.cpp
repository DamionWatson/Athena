#include "exfat.h"
#include "exfat_upcase.h"
#include "path.h"
#include "../lib/string.h"
#include "../drivers/rtc.h"
#include "../drivers/timer.h"

namespace {

constexpr uint32_t SECTOR = 512;
constexpr uint32_t EOC = 0xFFFFFFFF;
constexpr uint8_t T_BITMAP = 0x81, T_UPCASE = 0x82, T_LABEL = 0x83, T_FILE = 0x85, T_STREAM = 0xC0, T_NAME = 0xC1;
constexpr uint16_t A_DIR = 0x10, A_ARCHIVE = 0x20;
constexpr uint8_t F_ALLOC = 0x01, F_NOFATCHAIN = 0x02;
constexpr uint32_t IO_CHUNK = 64;              // sectors per device call

inline uint16_t rd16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
inline uint32_t rd32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24); }
inline uint64_t rd64(const uint8_t* p) { return rd32(p) | (static_cast<uint64_t>(rd32(p + 4)) << 32); }
inline void wr16(uint8_t* p, uint16_t v) { p[0] = static_cast<uint8_t>(v); p[1] = static_cast<uint8_t>(v >> 8); }
inline void wr32(uint8_t* p, uint32_t v) { wr16(p, static_cast<uint16_t>(v)); wr16(p + 2, static_cast<uint16_t>(v >> 16)); }
inline void wr64(uint8_t* p, uint64_t v) { wr32(p, static_cast<uint32_t>(v)); wr32(p + 4, static_cast<uint32_t>(v >> 32)); }

uint16_t set_checksum(const uint8_t* e, int count) {
    uint16_t c = 0;
    for (int i = 0; i < count * 32; ++i) {
        if (i == 2 || i == 3) continue;
        c = static_cast<uint16_t>(((c & 1) ? 0x8000 : 0) + (c >> 1) + e[i]);
    }
    return c;
}

// FAT-style packed date/time, as exFAT timestamps use.
uint32_t timestamp(uint8_t* tenms) {
    rtc::DateTime t = rtc::now();
    uint32_t y = t.year < 1980 ? 0 : t.year - 1980u;
    if (tenms) *tenms = static_cast<uint8_t>((t.second & 1) * 100);
    uint32_t date = (y << 9) | (t.month << 5) | t.day;
    uint32_t time = (t.hour << 11) | (t.minute << 5) | (t.second / 2);
    return (date << 16) | time;
}

bool valid_name(const char* n, int len) {
    if (len < 1 || len > 255) return false;
    if (len == 1 && n[0] == '.') return false;
    if (len == 2 && n[0] == '.' && n[1] == '.') return false;
    for (int i = 0; i < len; ++i) {
        uint8_t c = static_cast<uint8_t>(n[i]);
        if (c < 0x20 || c > 0x7E) return false;
        if (strchr("\"*/:<>?\\|", c)) return false;
    }
    return true;
}

uint32_t div_up(uint64_t a, uint32_t b) { return static_cast<uint32_t>((a + b - 1) / b); }

uint8_t zero_block[IO_CHUNK * SECTOR] __attribute__((aligned(16)));

} // namespace

ExfatFs::Chain ExfatFs::Set::chain() const {
    return {rd32(e[1] + 20), rd64(e[1] + 24), (e[1][1] & F_NOFATCHAIN) != 0};
}

ExfatFs* ExfatFs::probe(BlockDevice* dev) {
    auto* f = new ExfatFs(dev);
    if (!f) return nullptr;
    if (!f->mount()) { delete f; return nullptr; }
    return f;
}

ExfatFs::~ExfatFs() {
    flush();
    delete[] upcase_;
    delete[] bitmap_;
}

bool ExfatFs::mount() {
    uint8_t bs[SECTOR];
    if (!dev_->read(0, 1, bs) || memcmp(bs + 3, "EXFAT   ", 8) || bs[510] != 0x55 || bs[511] != 0xAA) return false;
    for (int i = 11; i < 64; ++i) if (bs[i]) return false;
    if (bs[108] != 9 || bs[109] > 16) return false;   // 512-byte sectors, clusters up to 32 MiB
    spc_ = 1u << bs[109];
    cluster_bytes_ = spc_ * SECTOR;
    uint64_t vol_len = rd64(bs + 72);
    fat_lba_ = rd32(bs + 80);
    uint32_t fat_len = rd32(bs + 84);
    heap_lba_ = rd32(bs + 88);
    clusters_ = rd32(bs + 92);
    root_cluster_ = rd32(bs + 96);
    uint16_t flags = rd16(bs + 106);
    uint8_t nfats = bs[110];
    if (fat_lba_ < 24 || nfats < 1 || nfats > 2 || clusters_ == 0 || clusters_ > 0xFFFFFFF5u) return false;
    if (static_cast<uint64_t>(fat_len) * (SECTOR / 4) < clusters_ + 2ull) return false;
    if (heap_lba_ + static_cast<uint64_t>(clusters_) * spc_ > vol_len) return false;
    if (heap_lba_ + static_cast<uint64_t>(clusters_) * spc_ > dev_->sectors) ro_ = true;
    if (nfats == 2) { ro_ = true; if (flags & 1) fat_lba_ += fat_len; }   // TexFAT: read the active FAT
    if (flags & 0x04) ro_ = true;                      // media failure
    if (!valid_cluster(root_cluster_)) return false;

    // Root directory size: the length of its FAT chain.
    uint32_t n = 0;
    for (uint32_t c = root_cluster_; c != EOC; c = fat_get(c)) {
        if (!valid_cluster(c) || ++n > clusters_) return false;
    }
    root_size_ = static_cast<uint64_t>(n) * cluster_bytes_;

    // Critical entries in the root: allocation bitmap, up-case table, label.
    Chain root{root_cluster_, root_size_, false};
    Chain up{};
    bool have_bitmap = false, have_up = false;
    for (uint64_t i = 0;; ++i) {
        Pos p;
        uint8_t e[32];
        if (!entry_pos(root, i, &p) || !read_entry(p, e) || e[0] == 0) break;
        if (e[0] == T_BITMAP && !have_bitmap) {
            bitmap_chain_ = {rd32(e + 20), rd64(e + 24), false};
            have_bitmap = true;
        } else if (e[0] == T_UPCASE && !have_up) {
            up = {rd32(e + 20), rd64(e + 24), false};
            have_up = true;
        } else if (e[0] == T_LABEL) {
            int cnt = e[1] > 11 ? 11 : e[1];
            for (int k = 0; k < cnt; ++k) {
                uint16_t ch = rd16(e + 2 + k * 2);
                label_[k] = ch < 128 ? static_cast<char>(ch) : '?';
            }
        }
    }
    if (!have_bitmap) return false;

    bitmap_bytes_ = (clusters_ + 7) / 8;
    if (bitmap_chain_.size < bitmap_bytes_ || !valid_cluster(bitmap_chain_.first)) return false;
    if (bitmap_bytes_ <= 16u * 1024 * 1024) {
        uint32_t padded = (bitmap_bytes_ + SECTOR - 1) / SECTOR * SECTOR;
        bitmap_ = new uint8_t[padded];
        if (!bitmap_ || !read_chain(bitmap_chain_, padded, bitmap_)) { delete[] bitmap_; bitmap_ = nullptr; return false; }
        for (uint32_t c = 2; c < clusters_ + 2; ++c) if (!bit(c)) ++free_;
    } else {
        ro_ = true;                                    // too big to keep in memory
    }

    if (have_up && up.size >= 256 && up.size <= 2 * 65536 * 2 && valid_cluster(up.first)) {
        uint32_t bytes = static_cast<uint32_t>(up.size);
        auto* raw = new uint8_t[(bytes + SECTOR - 1) / SECTOR * SECTOR];
        upcase_ = new uint16_t[65536];
        if (raw && upcase_ && read_chain(up, bytes, raw)) {
            uint32_t idx = 0;
            for (uint32_t k = 0; k + 1 < bytes && idx < 65536; k += 2) {
                uint16_t w = rd16(raw + k);
                if (w == 0xFFFF && k + 3 < bytes) {       // a run of characters that map to themselves
                    uint32_t cnt = rd16(raw + k + 2);
                    for (uint32_t j = 0; j < cnt && idx < 65536; ++j, ++idx) upcase_[idx] = static_cast<uint16_t>(idx);
                    k += 2;
                } else {
                    upcase_[idx++] = w;
                }
            }
            for (; idx < 65536; ++idx) upcase_[idx] = static_cast<uint16_t>(idx);
        } else {
            delete[] upcase_;
            upcase_ = nullptr;
        }
        delete[] raw;
    }
    if (!upcase_) ro_ = true;                          // name hashes would be wrong
    return true;
}

// ---------------------------------------------------------------- sectors

bool ExfatFs::sec_load(uint32_t lba) {
    if (sec_lba_ == lba) return true;
    sec_lba_ = 0xFFFFFFFF;
    if (!dev_->read(lba, 1, sec_)) return false;
    sec_lba_ = lba;
    return true;
}

uint32_t ExfatFs::fat_get(uint32_t c) {
    uint32_t lba = fat_lba_ + c / (SECTOR / 4);
    if (fat_sec_lba_ != lba) {
        if (!fat_flush()) return 0;
        if (!dev_->read(lba, 1, fat_sec_)) { fat_sec_lba_ = 0xFFFFFFFF; return 0; }
        fat_sec_lba_ = lba;
    }
    return rd32(fat_sec_ + (c % (SECTOR / 4)) * 4);
}

bool ExfatFs::fat_set(uint32_t c, uint32_t v) {
    fat_get(c);
    if (fat_sec_lba_ != fat_lba_ + c / (SECTOR / 4)) return false;
    wr32(fat_sec_ + (c % (SECTOR / 4)) * 4, v);
    fat_dirty_ = true;
    walk_first_ = 0;                                   // cached chain position may be stale
    return true;
}

bool ExfatFs::fat_flush() {
    if (!fat_dirty_) return true;
    fat_dirty_ = false;
    return dev_->write(fat_sec_lba_, 1, fat_sec_);
}

bool ExfatFs::nth_cluster(const Chain& ch, uint32_t n, uint32_t* out) {
    if (!valid_cluster(ch.first)) return false;
    if (ch.contiguous) {
        uint64_t c = static_cast<uint64_t>(ch.first) + n;
        if (c >= clusters_ + 2ull) return false;
        *out = static_cast<uint32_t>(c);
        return true;
    }
    uint32_t i = 0, c = ch.first;
    if (walk_first_ == ch.first && walk_n_ <= n) { i = walk_n_; c = walk_c_; }
    while (i < n) {
        c = fat_get(c);
        if (!valid_cluster(c)) return false;
        ++i;
    }
    walk_first_ = ch.first; walk_n_ = n; walk_c_ = c;
    *out = c;
    return true;
}

bool ExfatFs::read_chain(const Chain& ch, uint64_t len, uint8_t* out) {
    for (uint32_t n = 0; len; ++n) {
        uint32_t c;
        if (!nth_cluster(ch, n, &c)) return false;
        uint32_t lba = cluster_lba(c);
        uint32_t bytes = len < cluster_bytes_ ? static_cast<uint32_t>(len) : cluster_bytes_;
        uint32_t whole = bytes / SECTOR;
        for (uint32_t s = 0; s < whole;) {
            uint32_t k = whole - s < IO_CHUNK ? whole - s : IO_CHUNK;
            if (!dev_->read(lba + s, k, out + s * SECTOR)) return false;
            s += k;
        }
        if (bytes % SECTOR) {
            uint8_t tmp[SECTOR];
            if (!dev_->read(lba + whole, 1, tmp)) return false;
            memcpy(out + whole * SECTOR, tmp, bytes % SECTOR);
        }
        out += bytes;
        len -= bytes;
    }
    return true;
}

// ---------------------------------------------------------------- allocation

void ExfatFs::set_bit(uint32_t c, bool used) {
    uint32_t i = (c - 2) / 8;
    uint8_t m = static_cast<uint8_t>(1 << ((c - 2) % 8));
    if (used) bitmap_[i] |= m; else bitmap_[i] &= static_cast<uint8_t>(~m);
    if (i < dirty_lo_) dirty_lo_ = i;
    if (i > dirty_hi_) dirty_hi_ = i;
}

bool ExfatFs::bitmap_flush() {
    if (dirty_lo_ > dirty_hi_) return true;
    uint32_t s0 = dirty_lo_ / SECTOR, s1 = dirty_hi_ / SECTOR;
    dirty_lo_ = 0xFFFFFFFF;
    dirty_hi_ = 0;
    uint32_t per_cluster = spc_;
    for (uint32_t s = s0; s <= s1; ++s) {
        uint32_t c;
        if (!nth_cluster(bitmap_chain_, s / per_cluster, &c)) return false;
        if (!dev_->write(cluster_lba(c) + s % per_cluster, 1, bitmap_ + s * SECTOR)) return false;
    }
    return true;
}

int ExfatFs::flush() {
    bool ok = fat_flush();
    if (bitmap_) ok = bitmap_flush() && ok;
    return ok ? fs::OK : fs::ERR_IO;
}

// Allocates n clusters: one contiguous run if there is one (no FAT entries
// needed), otherwise scattered clusters linked through the FAT.
int ExfatFs::alloc(uint32_t n, Chain* out, bool zero) {
    *out = {0, 0, false};
    if (ro_ || !bitmap_) return fs::ERR_READ_ONLY;
    if (n == 0) return fs::OK;
    if (n > free_) return fs::ERR_NO_SPACE;
    uint32_t end = clusters_ + 2;
    auto find_run = [&](uint32_t from) -> uint32_t {
        uint32_t run = 0, start = 0;
        for (uint32_t c = from; c < end; ++c) {
            if ((c - 2) % 8 == 0 && c + 8 <= end && bitmap_[(c - 2) / 8] == 0xFF) { run = 0; c += 7; continue; }
            if (bit(c)) { run = 0; continue; }
            if (!run) start = c;
            if (++run == n) return start;
        }
        return 0;
    };
    uint32_t best = next_free_ > 2 && next_free_ < end ? find_run(next_free_) : 0;
    if (!best) best = find_run(2);
    if (best) {
        for (uint32_t i = 0; i < n; ++i) set_bit(best + i, true);
        *out = {best, static_cast<uint64_t>(n) * cluster_bytes_, true};
        next_free_ = best + n;
    } else {
        uint32_t prev = 0, got = 0;
        for (uint32_t c = 2; c < end && got < n; ++c) {
            if (bit(c)) continue;
            set_bit(c, true);
            if (prev) fat_set(prev, c); else out->first = c;
            prev = c;
            ++got;
        }
        fat_set(prev, EOC);
        out->size = static_cast<uint64_t>(n) * cluster_bytes_;
        next_free_ = prev + 1;
    }
    free_ -= n;
    if (zero) {
        for (uint32_t i = 0; i < n; ++i) {
            uint32_t c;
            if (!nth_cluster(*out, i, &c)) return fs::ERR_IO;
            for (uint32_t s = 0; s < spc_;) {
                uint32_t k = spc_ - s < IO_CHUNK ? spc_ - s : IO_CHUNK;
                if (!dev_->write(cluster_lba(c) + s, k, zero_block)) return fs::ERR_IO;
                s += k;
            }
            if (sec_lba_ >= cluster_lba(c) && sec_lba_ < cluster_lba(c) + spc_) sec_lba_ = 0xFFFFFFFF;
        }
    }
    return fs::OK;
}

void ExfatFs::free_chain(const Chain& ch) {
    if (!bitmap_ || !valid_cluster(ch.first)) return;
    uint32_t n = div_up(ch.size, cluster_bytes_);
    uint32_t c = ch.first;
    for (uint32_t i = 0; i < n && valid_cluster(c); ++i) {
        uint32_t next = ch.contiguous ? c + 1 : fat_get(c);
        if (bit(c)) { set_bit(c, false); ++free_; }
        c = next;
    }
}

int ExfatFs::write_data(const void* data, uint32_t size, Chain* out) {
    uint32_t n = div_up(size, cluster_bytes_);
    int r = alloc(n, out, false);
    if (r) return r;
    const uint8_t* src = static_cast<const uint8_t*>(data);
    uint32_t left = size;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t c;
        if (!nth_cluster(*out, i, &c)) return fs::ERR_IO;
        uint32_t lba = cluster_lba(c);
        uint32_t bytes = left < cluster_bytes_ ? left : cluster_bytes_;
        uint32_t whole = bytes / SECTOR;
        for (uint32_t s = 0; s < whole;) {
            uint32_t k = whole - s < IO_CHUNK ? whole - s : IO_CHUNK;
            if (!dev_->write(lba + s, k, src + s * SECTOR)) return fs::ERR_IO;
            s += k;
        }
        if (bytes % SECTOR) {
            uint8_t tmp[SECTOR] = {};
            memcpy(tmp, src + whole * SECTOR, bytes % SECTOR);
            if (!dev_->write(lba + whole, 1, tmp)) return fs::ERR_IO;
        }
        if (sec_lba_ >= lba && sec_lba_ < lba + spc_) sec_lba_ = 0xFFFFFFFF;
        src += bytes;
        left -= bytes;
    }
    out->size = size;
    return fs::OK;
}

// ---------------------------------------------------------------- directories

bool ExfatFs::entry_pos(const Chain& dir, uint64_t index, Pos* out) {
    uint64_t byte = index * 32;
    if (byte >= dir.size) return false;
    uint32_t c;
    if (!nth_cluster(dir, static_cast<uint32_t>(byte / cluster_bytes_), &c)) return false;
    uint32_t within = static_cast<uint32_t>(byte % cluster_bytes_);
    out->lba = cluster_lba(c) + within / SECTOR;
    out->off = static_cast<uint16_t>(within % SECTOR);
    return true;
}

bool ExfatFs::read_entry(Pos p, uint8_t* out) {
    if (!sec_load(p.lba)) return false;
    memcpy(out, sec_ + p.off, 32);
    return true;
}

bool ExfatFs::write_entry(Pos p, const uint8_t* e) {
    if (!sec_load(p.lba)) return false;
    memcpy(sec_ + p.off, e, 32);
    return dev_->write(p.lba, 1, sec_);
}

// Calls fn(const Set&) for every valid file entry set; fn returns false to stop.
template <typename Fn>
int ExfatFs::walk(const Chain& dir, Fn fn) {
    Set* s = new Set;
    if (!s) return fs::ERR_NO_MEMORY;
    int result = fs::OK;
    for (uint64_t i = 0;;) {
        Pos p;
        uint8_t e[32];
        if (!entry_pos(dir, i, &p)) break;
        if (!read_entry(p, e)) { result = fs::ERR_IO; break; }
        uint8_t t = e[0];
        if (t == 0) break;                             // end of directory
        if (!(t & 0x80)) { ++i; continue; }            // free or deleted
        if (t != T_FILE) { i += 1 + (((t & 0xE0) == 0xA0) ? e[1] : 0); continue; }
        int sc = e[1];
        bool ok = sc >= 2 && sc + 1 <= MAX_SET;
        if (ok) {
            s->count = sc + 1;
            memcpy(s->e[0], e, 32);
            s->pos[0] = p;
            for (int k = 1; ok && k <= sc; ++k)
                ok = entry_pos(dir, i + k, &s->pos[k]) && read_entry(s->pos[k], s->e[k]);
        }
        if (ok) {
            int len = s->e[1][3];
            int need = (len + 14) / 15;
            ok = s->e[1][0] == T_STREAM && len > 0 && need <= sc - 1 &&
                 rd16(s->e[0] + 2) == set_checksum(s->e[0], s->count);
            for (int k = 0; ok && k < need; ++k) ok = s->e[2 + k][0] == T_NAME;
            if (ok) {
                s->name_len = len;
                for (int k = 0; k < len; ++k) s->name[k] = rd16(s->e[2 + k / 15] + 2 + (k % 15) * 2);
            }
        }
        i += 1 + sc;
        if (ok && !fn(*s)) break;
    }
    delete s;
    return result;
}

bool ExfatFs::name_matches(const Set& s, const char* name, int len) const {
    if (s.name_len != len) return false;
    for (int k = 0; k < len; ++k) {
        uint16_t a = s.name[k], b = static_cast<uint8_t>(name[k]);
        if (b == '?' && a >= 128) continue;            // listed as '?': matches any non-ASCII char
        if (up(a) != up(b)) return false;
    }
    return true;
}

void ExfatFs::to_dirent(const Set& s, fs::DirEntry* out) const {
    int n = s.name_len < fs::NAME_MAX - 1 ? s.name_len : fs::NAME_MAX - 1;
    for (int k = 0; k < n; ++k) out->name[k] = s.name[k] < 128 ? static_cast<char>(s.name[k]) : '?';
    out->name[n] = 0;
    out->is_dir = s.is_dir();
    uint64_t size = rd64(s.e[1] + 24);
    out->size = out->is_dir ? 0 : (size > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(size));
    uint32_t ts = rd32(s.e[0] + 12);
    uint32_t date = ts >> 16, time = ts & 0xFFFF;
    out->year = static_cast<uint16_t>(1980 + (date >> 9));
    out->month = static_cast<uint8_t>((date >> 5) & 15);
    out->day = static_cast<uint8_t>(date & 31);
    out->hour = static_cast<uint8_t>(time >> 11);
    out->minute = static_cast<uint8_t>((time >> 5) & 63);
}

int ExfatFs::find_in(const Dir& dir, const char* name, int len, Set* out) {
    bool found = false;
    int r = walk(dir.ch, [&](const Set& s) {
        if (!name_matches(s, name, len)) return true;
        memcpy(out, &s, sizeof(Set));
        found = true;
        return false;
    });
    if (r) return r;
    return found ? fs::OK : fs::ERR_NOT_FOUND;
}

// Resolves the directory named by the first `len` characters of `path`.
int ExfatFs::resolve_dir(const char* path, int len, Dir* out) {
    out->ch = {root_cluster_, root_size_, false};
    out->root = true;
    int i = 0;
    while (i < len) {
        while (i < len && path[i] == '/') ++i;
        if (i >= len) break;
        int start = i;
        while (i < len && path[i] != '/') ++i;
        int r = find_in(*out, path + start, i - start, &out->self);
        if (r) return r;
        if (!out->self.is_dir()) return fs::ERR_NOT_DIR;
        out->ch = out->self.chain();
        out->root = false;
    }
    return fs::OK;
}

// Splits "/a/b/name" into the directory /a/b and "name".
int ExfatFs::split(const char* path, Dir* parent, const char** name, int* len) {
    int n = static_cast<int>(strlen(path));
    while (n > 1 && path[n - 1] == '/') --n;
    int slash = n - 1;
    while (slash >= 0 && path[slash] != '/') --slash;
    *name = path + slash + 1;
    *len = n - slash - 1;
    if (*len <= 0) return fs::ERR_INVALID;             // the root itself
    return resolve_dir(path, slash < 0 ? 0 : slash, parent);
}

int ExfatFs::find(const char* path, Dir* parent, Set* out) {
    const char* name;
    int len;
    int r = split(path, parent, &name, &len);
    if (r) return r;
    return find_in(*parent, name, len, out);
}

// Writes a set's entries, one device write per sector touched.
int ExfatFs::store_set(Set* s) {
    uint32_t cur = 0xFFFFFFFF;
    for (int k = 0; k < s->count; ++k) {
        if (s->pos[k].lba != cur) {
            if (cur != 0xFFFFFFFF && !dev_->write(cur, 1, sec_)) return fs::ERR_IO;
            if (!sec_load(s->pos[k].lba)) return fs::ERR_IO;
            cur = s->pos[k].lba;
        }
        memcpy(sec_ + s->pos[k].off, s->e[k], 32);
    }
    if (cur != 0xFFFFFFFF && !dev_->write(cur, 1, sec_)) return fs::ERR_IO;
    return fs::OK;
}

int ExfatFs::erase_set(const Set& set) {
    Set* s = new Set;
    if (!s) return fs::ERR_NO_MEMORY;
    memcpy(s, &set, sizeof(Set));
    for (int k = 0; k < s->count; ++k) s->e[k][0] &= 0x7F;
    int r = store_set(s);
    delete s;
    return r;
}

void ExfatFs::make_set(Set* s, const char* name, int len, uint16_t attr) {
    memset(s, 0, sizeof(Set));
    s->count = 2 + (len + 14) / 15;
    s->e[0][0] = T_FILE;
    s->e[0][1] = static_cast<uint8_t>(s->count - 1);
    wr16(s->e[0] + 4, attr);
    uint8_t ms;
    uint32_t ts = timestamp(&ms);
    wr32(s->e[0] + 8, ts);
    wr32(s->e[0] + 12, ts);
    wr32(s->e[0] + 16, ts);
    s->e[0][20] = ms;
    s->e[0][21] = ms;
    s->e[1][0] = T_STREAM;
    s->e[1][1] = F_ALLOC;
    s->e[1][3] = static_cast<uint8_t>(len);
    s->name_len = len;
    for (int k = 0; k < len; ++k) {
        s->name[k] = static_cast<uint8_t>(name[k]);
        uint8_t* ne = s->e[2 + k / 15];
        ne[0] = T_NAME;
        wr16(ne + 2 + (k % 15) * 2, s->name[k]);
    }
}

namespace {
void set_stream(uint8_t* st, const ExfatFs::Chain& ch, uint64_t size) {
    st[1] = static_cast<uint8_t>(F_ALLOC | (ch.contiguous && ch.first ? F_NOFATCHAIN : 0));
    wr64(st + 8, size);                                // valid data length
    wr32(st + 20, ch.first);
    wr64(st + 24, size);
}
}

void ExfatFs::finish_set(Set* s) {
    uint16_t h = 0;
    for (int k = 0; k < s->name_len; ++k) {
        uint16_t u = up(s->name[k]);
        h = static_cast<uint16_t>(((h & 1) ? 0x8000 : 0) + (h >> 1) + (u & 0xFF));
        h = static_cast<uint16_t>(((h & 1) ? 0x8000 : 0) + (h >> 1) + (u >> 8));
    }
    wr16(s->e[1] + 4, h);
    wr16(s->e[0] + 2, set_checksum(s->e[0], s->count));
}

// Adds one zeroed cluster to a directory and records its new size.
int ExfatFs::extend_dir(Dir* dir) {
    Chain& ch = dir->ch;
    uint32_t n = static_cast<uint32_t>(ch.size / cluster_bytes_);
    if (n == 0) return fs::ERR_IO;
    uint32_t want = ch.first + n;
    if (ch.contiguous && valid_cluster(want) && bitmap_ && !bit(want) && free_) {
        set_bit(want, true);
        --free_;
        for (uint32_t s = 0; s < spc_;) {
            uint32_t k = spc_ - s < IO_CHUNK ? spc_ - s : IO_CHUNK;
            if (!dev_->write(cluster_lba(want) + s, k, zero_block)) return fs::ERR_IO;
            s += k;
        }
        if (sec_lba_ >= cluster_lba(want) && sec_lba_ < cluster_lba(want) + spc_) sec_lba_ = 0xFFFFFFFF;
    } else {
        Chain nc;
        int r = alloc(1, &nc, true);
        if (r) return r;
        uint32_t c = nc.first;
        if (ch.contiguous) {                           // switch the directory to a FAT chain
            for (uint32_t i = 0; i + 1 < n; ++i) fat_set(ch.first + i, ch.first + i + 1);
            fat_set(ch.first + n - 1, c);
            ch.contiguous = false;
        } else {
            uint32_t last;
            if (!nth_cluster(ch, n - 1, &last)) return fs::ERR_IO;
            fat_set(last, c);
        }
        fat_set(c, EOC);
    }
    ch.size += cluster_bytes_;
    if (dir->root) { root_size_ = ch.size; return flush(); }
    set_stream(dir->self.e[1], ch, ch.size);
    finish_set(&dir->self);
    int r = store_set(&dir->self);
    return r ? r : flush();
}

// Finds room for a new entry set in a directory (growing it if needed) and writes it.
int ExfatFs::insert(Dir* dir, Set* s) {
    for (int attempt = 0; attempt < 3; ++attempt) {
        uint64_t start = 0;
        int run = 0;
        for (uint64_t i = 0;; ++i) {
            Pos p;
            uint8_t e[32];
            if (!entry_pos(dir->ch, i, &p)) break;
            if (!read_entry(p, e)) return fs::ERR_IO;
            if (e[0] & 0x80) { run = 0; continue; }
            if (!run) start = i;
            if (++run == s->count) {
                for (int k = 0; k < s->count; ++k)
                    if (!entry_pos(dir->ch, start + k, &s->pos[k])) return fs::ERR_IO;
                return store_set(s);
            }
        }
        if (dir->ch.size >= 256ull * 1024 * 1024) return fs::ERR_NO_SPACE;   // exFAT directory limit
        int r = extend_dir(dir);
        if (r) return r;
    }
    return fs::ERR_NO_SPACE;
}

// ---------------------------------------------------------------- public API

int ExfatFs::info(fs::Info* out) {
    memset(out->label, 0, sizeof(out->label));
    memcpy(out->label, label_, sizeof(label_) - 1);
    out->type = "exFAT";
    out->read_only = ro_;
    out->cluster_bytes = cluster_bytes_;
    out->total_kb = static_cast<uint32_t>(static_cast<uint64_t>(clusters_) * cluster_bytes_ / 1024);
    out->free_kb = static_cast<uint32_t>(static_cast<uint64_t>(free_) * cluster_bytes_ / 1024);
    return fs::OK;
}

int ExfatFs::stat(const char* p, fs::DirEntry* out) {
    memset(out, 0, sizeof(*out));
    const char* s = p;
    while (*s == '/') ++s;
    if (!*s) { out->is_dir = true; return fs::OK; }
    Dir* parent = new Dir;
    Set* set = new Set;
    int r = (parent && set) ? find(p, parent, set) : fs::ERR_NO_MEMORY;
    if (r == fs::OK) to_dirent(*set, out);
    delete parent;
    delete set;
    return r;
}

int ExfatFs::list(const char* p, fs::ListFn fn, void* user) {
    Dir* d = new Dir;
    if (!d) return fs::ERR_NO_MEMORY;
    int r = resolve_dir(p, static_cast<int>(strlen(p)), d);
    if (r == fs::OK) {
        fs::DirEntry* de = new fs::DirEntry;
        r = walk(d->ch, [&](const Set& s) {
            to_dirent(s, de);
            return fn(*de, user);
        });
        delete de;
    }
    delete d;
    return r;
}

int ExfatFs::read_file(const char* p, char** data, uint32_t* size) {
    Dir* parent = new Dir;
    Set* s = new Set;
    int r = (parent && s) ? find(p, parent, s) : fs::ERR_NO_MEMORY;
    if (r == fs::OK && s->is_dir()) r = fs::ERR_IS_DIR;
    uint64_t len = r == fs::OK ? rd64(s->e[1] + 24) : 0;
    uint64_t valid = r == fs::OK ? rd64(s->e[1] + 8) : 0;
    if (r == fs::OK && len > 0x7FFFFFFF) r = fs::ERR_TOO_BIG;
    char* buf = nullptr;
    if (r == fs::OK) {
        if (valid > len) valid = len;
        buf = new char[static_cast<uint32_t>(len) + 1];
        if (!buf) r = fs::ERR_NO_MEMORY;
    }
    if (r == fs::OK) {
        memset(buf + valid, 0, static_cast<uint32_t>(len - valid) + 1);
        if (valid && !read_chain(s->chain(), valid, reinterpret_cast<uint8_t*>(buf))) r = fs::ERR_IO;
    }
    if (r == fs::OK) {
        *data = buf;
        *size = static_cast<uint32_t>(len);
    } else {
        delete[] buf;
    }
    delete parent;
    delete s;
    return r;
}

int ExfatFs::write_file(const char* p, const void* data, uint32_t size) {
    if (ro_) return fs::ERR_READ_ONLY;
    Dir* parent = new Dir;
    Set* s = new Set;
    if (!parent || !s) { delete parent; delete s; return fs::ERR_NO_MEMORY; }
    const char* name;
    int len;
    int r = split(p, parent, &name, &len);
    if (r == fs::OK && !valid_name(name, len)) r = fs::ERR_BAD_NAME;
    bool exists = false;
    if (r == fs::OK) {
        r = find_in(*parent, name, len, s);
        exists = r == fs::OK;
        if (exists && s->is_dir()) r = fs::ERR_IS_DIR;
        else if (r == fs::ERR_NOT_FOUND) r = fs::OK;
    }
    Chain ch{};
    if (r == fs::OK) r = write_data(data, size, &ch);
    if (r == fs::OK) {
        if (exists) {
            Chain old = s->chain();
            set_stream(s->e[1], ch, size);
            uint8_t ms;
            wr32(s->e[0] + 12, timestamp(&ms));
            wr32(s->e[0] + 16, rd32(s->e[0] + 12));
            s->e[0][21] = ms;
            wr16(s->e[0] + 4, static_cast<uint16_t>(rd16(s->e[0] + 4) | A_ARCHIVE));
            finish_set(s);
            r = store_set(s);
            free_chain(r == fs::OK ? old : ch);
        } else {
            make_set(s, name, len, A_ARCHIVE);
            set_stream(s->e[1], ch, size);
            finish_set(s);
            r = insert(parent, s);
            if (r) free_chain(ch);
        }
    } else if (ch.first) {
        free_chain(ch);
    }
    int f = flush();
    delete parent;
    delete s;
    return r ? r : f;
}

int ExfatFs::mkdir(const char* p) {
    if (ro_) return fs::ERR_READ_ONLY;
    Dir* parent = new Dir;
    Set* s = new Set;
    if (!parent || !s) { delete parent; delete s; return fs::ERR_NO_MEMORY; }
    const char* name;
    int len;
    int r = split(p, parent, &name, &len);
    if (r == fs::OK && !valid_name(name, len)) r = fs::ERR_BAD_NAME;
    if (r == fs::OK) {
        r = find_in(*parent, name, len, s);
        if (r == fs::OK) r = fs::ERR_EXISTS;
        else if (r == fs::ERR_NOT_FOUND) r = fs::OK;
    }
    Chain ch{};
    if (r == fs::OK) r = alloc(1, &ch, true);
    if (r == fs::OK) {
        make_set(s, name, len, A_DIR);
        set_stream(s->e[1], ch, cluster_bytes_);
        finish_set(s);
        r = insert(parent, s);
        if (r) free_chain(ch);
    }
    int f = flush();
    delete parent;
    delete s;
    return r ? r : f;
}

int ExfatFs::remove(const char* p) {
    if (ro_) return fs::ERR_READ_ONLY;
    Dir* parent = new Dir;
    Set* s = new Set;
    if (!parent || !s) { delete parent; delete s; return fs::ERR_NO_MEMORY; }
    int r = find(p, parent, s);
    if (r == fs::OK && s->is_dir()) {
        bool empty = true;
        r = walk(s->chain(), [&](const Set&) { empty = false; return false; });
        if (r == fs::OK && !empty) r = fs::ERR_NOT_EMPTY;
    }
    if (r == fs::OK) r = erase_set(*s);
    if (r == fs::OK) free_chain(s->chain());
    int f = flush();
    delete parent;
    delete s;
    return r ? r : f;
}

int ExfatFs::rename(const char* from, const char* to) {
    if (ro_) return fs::ERR_READ_ONLY;
    Dir* sp = new Dir;
    Dir* dp = new Dir;
    Set* s = new Set;
    Set* t = new Set;
    char* dest = new char[path::MAX];
    int r = (sp && dp && s && t && dest) ? fs::OK : fs::ERR_NO_MEMORY;
    if (r == fs::OK) {
        r = find(from, sp, s);
        if (r == fs::ERR_INVALID) r = fs::ERR_NOT_FOUND;
    }
    if (r == fs::OK) {
        strncpy(dest, to, path::MAX - 1);
        dest[path::MAX - 1] = 0;
        fs::DirEntry st;
        if (stat(dest, &st) == fs::OK && st.is_dir) {  // into an existing directory
            bool same = strlen(from) == strlen(dest);  // "mv a A": a case-only rename of a folder
            for (size_t i = 0; same && from[i]; ++i)
                same = up(static_cast<uint8_t>(from[i])) == up(static_cast<uint8_t>(dest[i]));
            if (!same && !path::join(to, path::basename(from), dest)) r = fs::ERR_INVALID;
        }
    }
    if (r == fs::OK && s->is_dir()) {                  // not into itself
        size_t fl = strlen(from);
        if (!strncmp(dest, from, fl) && dest[fl] == '/') r = fs::ERR_INVALID;
    }
    const char* name = nullptr;
    int len = 0;
    if (r == fs::OK) r = split(dest, dp, &name, &len);
    if (r == fs::OK && !valid_name(name, len)) r = fs::ERR_BAD_NAME;
    if (r == fs::OK) {
        int f = find_in(*dp, name, len, t);
        bool self = f == fs::OK && t->pos[0].lba == s->pos[0].lba && t->pos[0].off == s->pos[0].off;
        if (f == fs::OK && !self) r = fs::ERR_EXISTS;
        else if (f != fs::OK && f != fs::ERR_NOT_FOUND) r = f;
    }
    if (r == fs::OK) {
        make_set(t, name, len, 0);
        memcpy(t->e[0] + 4, s->e[0] + 4, 28);          // attributes and timestamps
        t->e[1][1] = s->e[1][1];
        memcpy(t->e[1] + 8, s->e[1] + 8, 24);          // lengths and first cluster
        finish_set(t);
        r = insert(dp, t);
        if (r == fs::OK) r = erase_set(*s);
    }
    int f = flush();
    delete sp; delete dp; delete s; delete t; delete[] dest;
    return r ? r : f;
}

// ---------------------------------------------------------------- format

int ExfatFs::format(BlockDevice* dev, const char* label) {
    uint32_t total = dev->sectors;
    if (total < 2048) return fs::ERR_NO_SPACE;         // exFAT needs at least 1 MiB
    uint64_t bytes = static_cast<uint64_t>(total) * SECTOR;
    uint32_t shift = bytes <= 256ull << 20 ? 3 : bytes <= 32ull << 30 ? 6 : 8;   // 4K, 32K, 128K clusters
    uint32_t spc = 1u << shift, cb = spc * SECTOR;
    uint32_t fat_off = 128;
    uint32_t cc = (total - fat_off) / spc, fat_len = 0, heap = 0;
    for (int i = 0; i < 3; ++i) {
        fat_len = div_up((cc + 2ull) * 4, SECTOR);
        fat_len = (fat_len + spc - 1) / spc * spc;
        heap = (fat_off + fat_len + spc - 1) / spc * spc;
        if (heap >= total) return fs::ERR_NO_SPACE;
        cc = (total - heap) / spc;
    }
    uint32_t bm_bytes = (cc + 7) / 8, bm_cl = div_up(bm_bytes, cb);
    uint32_t up_bytes = exfat_upcase_words * 2, up_cl = div_up(up_bytes, cb);
    uint32_t used = bm_cl + up_cl + 1;
    if (cc < used + 4) return fs::ERR_NO_SPACE;
    uint32_t bm_first = 2, up_first = 2 + bm_cl, root_first = up_first + up_cl;

    // FAT: zero it, then the media entries and the chains of bitmap, up-case table and root.
    for (uint32_t s = 0; s < fat_len;) {
        uint32_t k = fat_len - s < IO_CHUNK ? fat_len - s : IO_CHUNK;
        if (!dev->write(fat_off + s, k, zero_block)) return fs::ERR_IO;
        s += k;
    }
    uint32_t head_sectors = div_up((2ull + used) * 4, SECTOR);
    uint8_t* buf = new uint8_t[head_sectors * SECTOR > cb ? head_sectors * SECTOR : cb];
    if (!buf) return fs::ERR_NO_MEMORY;
    memset(buf, 0, head_sectors * SECTOR);
    wr32(buf, 0xFFFFFFF8);
    wr32(buf + 4, EOC);
    auto chain = [&](uint32_t first, uint32_t n) {
        for (uint32_t i = 0; i < n; ++i) wr32(buf + (first + i) * 4, i + 1 < n ? first + i + 1 : EOC);
    };
    chain(bm_first, bm_cl);
    chain(up_first, up_cl);
    chain(root_first, 1);
    int r = dev->write(fat_off, head_sectors, buf) ? fs::OK : fs::ERR_IO;

    auto write_cluster = [&](uint32_t c, const uint8_t* data) {
        uint32_t lba = heap + (c - 2) * spc;
        for (uint32_t s = 0; s < spc;) {
            uint32_t k = spc - s < IO_CHUNK ? spc - s : IO_CHUNK;
            if (!dev->write(lba + s, k, data + s * SECTOR)) return false;
            s += k;
        }
        return true;
    };
    // Allocation bitmap: the first `used` clusters are taken.
    for (uint32_t i = 0; r == fs::OK && i < bm_cl; ++i) {
        memset(buf, 0, cb);
        uint64_t first_bit = static_cast<uint64_t>(i) * cb * 8;
        for (uint32_t b = 0; b < used; ++b)
            if (b >= first_bit && b < first_bit + cb * 8ull) buf[(b - first_bit) / 8] |= static_cast<uint8_t>(1 << (b % 8));
        if (!write_cluster(bm_first + i, buf)) r = fs::ERR_IO;
    }
    // Up-case table.
    for (uint32_t i = 0; r == fs::OK && i < up_cl; ++i) {
        memset(buf, 0, cb);
        uint32_t off = i * cb, n = up_bytes - off < cb ? up_bytes - off : cb;
        for (uint32_t k = 0; k < n; k += 2) wr16(buf + k, exfat_upcase[(off + k) / 2]);
        if (!write_cluster(up_first + i, buf)) r = fs::ERR_IO;
    }
    // Root directory: label, bitmap and up-case entries.
    if (r == fs::OK) {
        memset(buf, 0, cb);
        uint8_t* e = buf;
        e[0] = T_LABEL;
        int n = 0;
        for (; label && label[n] && n < 11; ++n) wr16(e + 2 + n * 2, static_cast<uint8_t>(label[n]));
        e[1] = static_cast<uint8_t>(n);
        e += 32;
        e[0] = T_BITMAP;
        wr32(e + 20, bm_first);
        wr64(e + 24, bm_bytes);
        e += 32;
        e[0] = T_UPCASE;
        wr32(e + 4, exfat_upcase_checksum);
        wr32(e + 20, up_first);
        wr64(e + 24, up_bytes);
        if (!write_cluster(root_first, buf)) r = fs::ERR_IO;
    }
    delete[] buf;
    if (r) return r;

    // Boot region (sectors 0-11) and its backup (12-23).
    auto* boot = new uint8_t[12 * SECTOR];
    if (!boot) return fs::ERR_NO_MEMORY;
    memset(boot, 0, 12 * SECTOR);
    uint8_t* bs = boot;
    bs[0] = 0xEB; bs[1] = 0x76; bs[2] = 0x90;
    memcpy(bs + 3, "EXFAT   ", 8);
    wr64(bs + 64, dev->offset());
    wr64(bs + 72, total);
    wr32(bs + 80, fat_off);
    wr32(bs + 84, fat_len);
    wr32(bs + 88, heap);
    wr32(bs + 92, cc);
    wr32(bs + 96, root_first);
    wr32(bs + 100, timestamp(nullptr) ^ timer::ticks() * 2654435761u);
    wr16(bs + 104, 0x0100);
    bs[108] = 9;
    bs[109] = static_cast<uint8_t>(shift);
    bs[110] = 1;
    bs[111] = 0x80;
    bs[112] = static_cast<uint8_t>(used * 100ull / cc);
    memset(bs + 120, 0xF4, 390);                       // boot code: hlt
    bs[510] = 0x55; bs[511] = 0xAA;
    for (int s = 1; s <= 8; ++s) { boot[s * SECTOR + 510] = 0x55; boot[s * SECTOR + 511] = 0xAA; }
    uint32_t sum = 0;
    for (uint32_t i = 0; i < 11 * SECTOR; ++i) {
        if (i == 106 || i == 107 || i == 112) continue;
        sum = ((sum & 1) ? 0x80000000u : 0) + (sum >> 1) + boot[i];
    }
    for (uint32_t i = 0; i < SECTOR; i += 4) wr32(boot + 11 * SECTOR + i, sum);
    bool ok = dev->write(12, 12, boot) && dev->write(1, 11, boot + SECTOR) && dev->write(0, 1, boot);
    delete[] boot;
    return ok ? fs::OK : fs::ERR_IO;
}
