#include "fat16.h"
#include "path.h"
#include "../drivers/ata.h"
#include "../drivers/rtc.h"
#include "../lib/string.h"

namespace {

constexpr uint32_t SECTOR = 512;
constexpr uint16_t FAT_EOC = 0xFFFF;
constexpr uint8_t ATTR_READONLY = 0x01, ATTR_VOLUME = 0x08, ATTR_DIR = 0x10, ATTR_ARCHIVE = 0x20, ATTR_LFN = 0x0F;
constexpr uint8_t DELETED = 0xE5;

struct __attribute__((packed)) RawEntry {
    char name[11];
    uint8_t attr, nt_reserved, ctime_tenth;
    uint16_t ctime, cdate, adate, cluster_hi, mtime, mdate, cluster;
    uint32_t size;
};
static_assert(sizeof(RawEntry) == 32, "FAT directory entry must be 32 bytes");

struct Slot { uint32_t lba; uint16_t index; };   // where a directory entry lives

struct Volume {
    uint32_t part_lba, fat_lba, root_lba, data_lba;
    uint32_t spc, nfats, fat_sectors, root_sectors, clusters;
    char label[12];
} vol;

bool is_mounted = false;
uint16_t* fat = nullptr;          // whole FAT, cached in memory
uint8_t* fat_dirty = nullptr;     // one flag per FAT sector
uint8_t sec[SECTOR];              // scratch sector buffer (the FS is not re-entrant)

inline RawEntry* entries(uint8_t* s) { return reinterpret_cast<RawEntry*>(s); }
inline uint32_t cluster_lba(uint16_t c) { return vol.data_lba + (c - 2) * vol.spc; }
inline uint32_t cluster_bytes() { return vol.spc * SECTOR; }

// ---------- names ----------
bool valid_char(char c) {
    if (c >= 'A' && c <= 'Z') return true;
    if (c >= '0' && c <= '9') return true;
    for (const char* p = "!#$%&'()-@^_`{}~"; *p; ++p) if (*p == c) return true;
    return false;
}

char upper(char c) { return (c >= 'a' && c <= 'z') ? static_cast<char>(c - 32) : c; }
char lower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c; }

// "readme.txt" -> "README  TXT". `len` limits how much of `name` is used.
bool to_83(const char* name, int len, char out[11]) {
    memset(out, ' ', 11);
    if (len == 1 && name[0] == '.') { out[0] = '.'; return true; }
    if (len == 2 && name[0] == '.' && name[1] == '.') { out[0] = out[1] = '.'; return true; }
    int i = 0, n = 0;
    for (; i < len && name[i] != '.'; ++i) {
        char c = upper(name[i]);
        if (n >= 8 || !valid_char(c)) return false;
        out[n++] = c;
    }
    if (n == 0) return false;
    if (i < len) {                                  // extension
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

void from_83(const char raw[11], char out[13]) {
    int n = 0;
    for (int i = 0; i < 8 && raw[i] != ' '; ++i) out[n++] = lower(raw[i]);
    if (raw[8] != ' ') {
        out[n++] = '.';
        for (int i = 8; i < 11 && raw[i] != ' '; ++i) out[n++] = lower(raw[i]);
    }
    out[n] = 0;
}

struct Stamp { uint16_t date, time; };
Stamp stamp() {
    rtc::DateTime t = rtc::now();
    uint16_t y = t.year < 1980 ? 0 : static_cast<uint16_t>(t.year - 1980);
    return {static_cast<uint16_t>((y << 9) | (t.month << 5) | t.day),
            static_cast<uint16_t>((t.hour << 11) | (t.minute << 5) | (t.second / 2))};
}

void to_dirent(const RawEntry& r, fs::DirEntry* out) {
    from_83(r.name, out->name);
    out->is_dir = r.attr & ATTR_DIR;
    out->size = r.size;
    out->year = static_cast<uint16_t>(1980 + (r.mdate >> 9));
    out->month = (r.mdate >> 5) & 0x0F;
    out->day = r.mdate & 0x1F;
    out->hour = r.mtime >> 11;
    out->minute = (r.mtime >> 5) & 0x3F;
}

// ---------- disk + FAT ----------
bool read_sec(uint32_t lba) { return ata::read(lba, 1, sec); }
bool write_sec(uint32_t lba) { return ata::write(lba, 1, sec); }

void fat_set(uint16_t c, uint16_t v) {
    fat[c] = v;
    fat_dirty[(c * 2) / SECTOR] = 1;
}

bool fat_flush() {
    for (uint32_t i = 0; i < vol.fat_sectors; ++i) {
        if (!fat_dirty[i]) continue;
        const uint8_t* src = reinterpret_cast<const uint8_t*>(fat) + i * SECTOR;
        for (uint32_t f = 0; f < vol.nfats; ++f)
            if (!ata::write(vol.fat_lba + f * vol.fat_sectors + i, 1, src)) return false;
        fat_dirty[i] = 0;
    }
    return true;
}

inline bool is_end(uint16_t c) { return c < 2 || c >= 0xFFF8; }

uint32_t count_free() {
    uint32_t n = 0;
    for (uint32_t c = 2; c < vol.clusters + 2; ++c) n += fat[c] == 0;
    return n;
}

uint32_t chain_length(uint16_t c) {
    uint32_t n = 0;
    while (!is_end(c) && n <= vol.clusters) { ++n; c = fat[c]; }
    return n;
}

void free_chain(uint16_t c) {
    uint32_t guard = 0;
    while (!is_end(c) && guard++ <= vol.clusters) {
        uint16_t next = fat[c];
        fat_set(c, 0);
        c = next;
    }
}

// Allocates one cluster, marks it end-of-chain and zeroes it on disk. 0 = disk full.
uint16_t alloc_cluster() {
    for (uint32_t c = 2; c < vol.clusters + 2; ++c) {
        if (fat[c]) continue;
        fat_set(static_cast<uint16_t>(c), FAT_EOC);
        memset(sec, 0, SECTOR);
        for (uint32_t s = 0; s < vol.spc; ++s)
            if (!write_sec(cluster_lba(static_cast<uint16_t>(c)) + s)) return 0;
        return static_cast<uint16_t>(c);
    }
    return 0;
}

// ---------- directories ----------
// Visits every slot of a directory (cluster 0 = root). The callback may modify the
// entry and set *dirty to have the sector written back; it returns false to stop.
// Returns 1 if the callback stopped the walk, 0 at the end, ERR_IO on disk errors.
using WalkFn = bool (*)(RawEntry* e, Slot s, bool* dirty, void* ctx);

int walk_dir(uint16_t dir, WalkFn fn, void* ctx) {
    auto visit = [&](uint32_t lba) -> int {
        if (!read_sec(lba)) return fs::ERR_IO;
        for (uint16_t i = 0; i < SECTOR / 32; ++i) {
            bool dirty = false;
            bool go = fn(&entries(sec)[i], Slot{lba, i}, &dirty, ctx);
            if (dirty && !write_sec(lba)) return fs::ERR_IO;
            if (!go) return 1;
        }
        return 0;
    };
    if (dir == 0) {
        for (uint32_t s = 0; s < vol.root_sectors; ++s) {
            int r = visit(vol.root_lba + s);
            if (r) return r;
        }
        return 0;
    }
    uint32_t guard = 0;
    for (uint16_t c = dir; !is_end(c) && guard++ <= vol.clusters; c = fat[c]) {
        for (uint32_t s = 0; s < vol.spc; ++s) {
            int r = visit(cluster_lba(c) + s);
            if (r) return r;
        }
    }
    return 0;
}

inline bool is_live(const RawEntry* e) {
    uint8_t first = static_cast<uint8_t>(e->name[0]);
    return first != 0 && first != DELETED && e->attr != ATTR_LFN && !(e->attr & ATTR_VOLUME);
}

struct FindCtx { const char* name83; RawEntry entry; Slot slot; bool found; };

bool find_cb(RawEntry* e, Slot s, bool*, void* c) {
    auto* ctx = static_cast<FindCtx*>(c);
    if (e->name[0] == 0) return false;                       // end of directory
    if (!is_live(e) || memcmp(e->name, ctx->name83, 11)) return true;
    ctx->entry = *e; ctx->slot = s; ctx->found = true;
    return false;
}

int find_in_dir(uint16_t dir, const char name83[11], RawEntry* out, Slot* slot) {
    FindCtx ctx{name83, {}, {}, false};
    int r = walk_dir(dir, find_cb, &ctx);
    if (r < 0) return r;
    if (!ctx.found) return fs::ERR_NOT_FOUND;
    if (out) *out = ctx.entry;
    if (slot) *slot = ctx.slot;
    return fs::OK;
}

// Resolves an absolute path. The root is reported as a directory with cluster 0
// and slot.lba == 0.
int lookup(const char* p, RawEntry* out, Slot* slot) {
    if (p[0] != '/') return fs::ERR_INVALID;
    RawEntry cur{};
    memset(cur.name, ' ', 11);
    cur.attr = ATTR_DIR;
    Slot cur_slot{0, 0};
    const char* s = p;
    while (*s) {
        while (*s == '/') ++s;
        if (!*s) break;
        const char* comp = s;
        while (*s && *s != '/') ++s;
        if (!(cur.attr & ATTR_DIR)) return fs::ERR_NOT_DIR;
        char n83[11];
        if (!to_83(comp, static_cast<int>(s - comp), n83)) return fs::ERR_NOT_FOUND;
        int r = find_in_dir(cur.cluster, n83, &cur, &cur_slot);
        if (r) return r;
    }
    if (out) *out = cur;
    if (slot) *slot = cur_slot;
    return fs::OK;
}

// Splits "/a/b/c.txt" into the parent directory's cluster and the 8.3 name "C       TXT".
int split_parent(const char* p, uint16_t* parent, char name83[11]) {
    const char* base = path::basename(p);
    if (!*base) return fs::ERR_INVALID;                      // the root itself
    char parent_path[path::MAX];
    int plen = static_cast<int>(base - p);
    if (plen >= path::MAX) return fs::ERR_INVALID;
    memcpy(parent_path, p, plen);
    parent_path[plen] = 0;
    if (plen > 1) parent_path[plen - 1] = 0;                 // drop trailing '/'
    RawEntry dir;
    int r = lookup(parent_path, &dir, nullptr);
    if (r) return r;
    if (!(dir.attr & ATTR_DIR)) return fs::ERR_NOT_DIR;
    if (!to_83(base, static_cast<int>(strlen(base)), name83) || name83[0] == '.') return fs::ERR_BAD_NAME;
    *parent = dir.cluster;
    return fs::OK;
}

bool free_slot_cb(RawEntry* e, Slot s, bool*, void* c) {
    uint8_t first = static_cast<uint8_t>(e->name[0]);
    if (first != 0 && first != DELETED) return true;
    *static_cast<Slot*>(c) = s;
    return false;
}

int write_slot(Slot s, const RawEntry& e) {
    if (!read_sec(s.lba)) return fs::ERR_IO;
    entries(sec)[s.index] = e;
    return write_sec(s.lba) ? fs::OK : fs::ERR_IO;
}

// Adds an entry to a directory, growing a subdirectory by one cluster if it is full.
int add_entry(uint16_t dir, const RawEntry& e, Slot* where) {
    Slot s{0, 0};
    int r = walk_dir(dir, free_slot_cb, &s);
    if (r < 0) return r;
    if (r == 0) {                                            // no free slot
        if (dir == 0) return fs::ERR_NO_SPACE;               // root has a fixed size
        uint16_t last = dir;
        while (!is_end(fat[last])) last = fat[last];
        uint16_t c = alloc_cluster();
        if (!c) return fs::ERR_NO_SPACE;
        fat_set(last, c);
        s = Slot{cluster_lba(c), 0};
    }
    r = write_slot(s, e);
    if (r) return r;
    if (where) *where = s;
    return fat_flush() ? fs::OK : fs::ERR_IO;
}

// Marks an entry deleted, along with any long-file-name entries just before it
// (written by Windows/Linux), so other systems see no orphans.
struct DeleteCtx { const char* name83; Slot lfn[20]; int nlfn; bool done; };

bool delete_cb(RawEntry* e, Slot s, bool* dirty, void* c) {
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

int delete_entry(uint16_t dir, const char name83[11]) {
    DeleteCtx ctx{name83, {}, 0, false};
    int r = walk_dir(dir, delete_cb, &ctx);
    if (r < 0) return r;
    if (!ctx.done) return fs::ERR_NOT_FOUND;
    for (int i = 0; i < ctx.nlfn; ++i) {
        if (!read_sec(ctx.lfn[i].lba)) return fs::ERR_IO;
        entries(sec)[ctx.lfn[i].index].name[0] = static_cast<char>(DELETED);
        if (!write_sec(ctx.lfn[i].lba)) return fs::ERR_IO;
    }
    return fs::OK;
}

bool empty_cb(RawEntry* e, Slot, bool*, void* c) {
    if (e->name[0] == 0) return false;
    if (!is_live(e) || e->name[0] == '.') return true;
    *static_cast<bool*>(c) = false;
    return false;
}

struct ListCtx { fs::ListFn fn; void* user; };

bool list_cb(RawEntry* e, Slot, bool*, void* c) {
    auto* ctx = static_cast<ListCtx*>(c);
    if (e->name[0] == 0) return false;
    if (!is_live(e) || e->name[0] == '.') return true;
    fs::DirEntry d;
    to_dirent(*e, &d);
    return ctx->fn(d, ctx->user);
}

} // namespace

namespace fs {

const char* strerror(int err) {
    switch (err) {
        case OK: return "success";
        case ERR_NOT_FOUND: return "no such file or directory";
        case ERR_EXISTS: return "already exists";
        case ERR_NOT_DIR: return "not a directory";
        case ERR_IS_DIR: return "is a directory";
        case ERR_NOT_EMPTY: return "directory not empty";
        case ERR_NO_SPACE: return "no space left on disk";
        case ERR_BAD_NAME: return "invalid name (use 8.3 names like NOTES.TXT)";
        case ERR_IO: return "disk I/O error";
        case ERR_NOT_MOUNTED: return "no file system mounted";
        case ERR_NO_MEMORY: return "out of memory";
        default: return "invalid operation";
    }
}

bool mount() {
    if (!ata::init()) return false;
    if (!read_sec(0) || sec[510] != 0x55 || sec[511] != 0xAA) return false;
    uint32_t lba = 0;
    for (int i = 0; i < 4; ++i) {
        const uint8_t* pe = sec + 0x1BE + i * 16;
        if (pe[4] == 0x04 || pe[4] == 0x06 || pe[4] == 0x0E) {
            lba = pe[8] | (pe[9] << 8) | (pe[10] << 16) | (static_cast<uint32_t>(pe[11]) << 24);
            break;
        }
    }
    if (!lba || !read_sec(lba) || sec[510] != 0x55 || sec[511] != 0xAA) return false;

    uint16_t bps = static_cast<uint16_t>(sec[11] | (sec[12] << 8));
    uint32_t reserved = sec[14] | (sec[15] << 8);
    uint32_t root_entries = sec[17] | (sec[18] << 8);
    uint32_t total = sec[19] | (sec[20] << 8);
    if (!total) total = sec[32] | (sec[33] << 8) | (sec[34] << 16) | (static_cast<uint32_t>(sec[35]) << 24);
    vol.spc = sec[13];
    vol.nfats = sec[16];
    vol.fat_sectors = sec[22] | (sec[23] << 8);
    if (bps != SECTOR || !vol.spc || !vol.nfats || !vol.fat_sectors) return false;

    vol.part_lba = lba;
    vol.fat_lba = lba + reserved;
    vol.root_lba = vol.fat_lba + vol.nfats * vol.fat_sectors;
    vol.root_sectors = (root_entries * 32 + SECTOR - 1) / SECTOR;
    vol.data_lba = vol.root_lba + vol.root_sectors;
    vol.clusters = (total - (vol.data_lba - lba)) / vol.spc;
    if (vol.clusters < 4085 || vol.clusters >= 65525) return false;   // not FAT16
    memcpy(vol.label, sec + 43, 11);
    vol.label[11] = 0;
    for (int i = 10; i >= 0 && vol.label[i] == ' '; --i) vol.label[i] = 0;

    fat = new uint16_t[vol.fat_sectors * SECTOR / 2];
    fat_dirty = new uint8_t[vol.fat_sectors];
    if (!fat || !fat_dirty) return false;
    memset(fat_dirty, 0, vol.fat_sectors);
    if (!ata::read(vol.fat_lba, vol.fat_sectors, fat)) return false;
    is_mounted = true;
    return true;
}

bool mounted() { return is_mounted; }

int info(Info* out) {
    if (!is_mounted) return ERR_NOT_MOUNTED;
    memcpy(out->label, vol.label, 12);
    out->part_lba = vol.part_lba;
    out->cluster_bytes = cluster_bytes();
    out->total_clusters = vol.clusters;
    out->free_clusters = count_free();
    return OK;
}

int stat(const char* p, DirEntry* out) {
    if (!is_mounted) return ERR_NOT_MOUNTED;
    RawEntry e;
    int r = lookup(p, &e, nullptr);
    if (r) return r;
    to_dirent(e, out);
    if (p[0] == '/' && p[1] == 0) out->name[0] = 0;
    return OK;
}

int list(const char* p, ListFn fn, void* user) {
    if (!is_mounted) return ERR_NOT_MOUNTED;
    RawEntry dir;
    int r = lookup(p, &dir, nullptr);
    if (r) return r;
    if (!(dir.attr & ATTR_DIR)) return ERR_NOT_DIR;
    ListCtx ctx{fn, user};
    r = walk_dir(dir.cluster, list_cb, &ctx);
    return r < 0 ? r : OK;
}

int read_file(const char* p, char** data, uint32_t* size) {
    if (!is_mounted) return ERR_NOT_MOUNTED;
    RawEntry e;
    int r = lookup(p, &e, nullptr);
    if (r) return r;
    if (e.attr & ATTR_DIR) return ERR_IS_DIR;
    char* buf = new char[e.size + 1];
    if (!buf) return ERR_NO_MEMORY;
    uint32_t done = 0;
    uint32_t guard = 0;
    for (uint16_t c = e.cluster; done < e.size && !is_end(c) && guard++ <= vol.clusters; c = fat[c]) {
        for (uint32_t s = 0; s < vol.spc && done < e.size; ++s) {
            uint32_t n = e.size - done < SECTOR ? e.size - done : SECTOR;
            bool ok = n == SECTOR ? ata::read(cluster_lba(c) + s, 1, buf + done)
                                  : (read_sec(cluster_lba(c) + s) && (memcpy(buf + done, sec, n), true));
            if (!ok) { delete[] buf; return ERR_IO; }
            done += n;
        }
    }
    buf[done] = 0;
    *data = buf;
    *size = done;
    return OK;
}

int write_file(const char* p, const void* data, uint32_t size) {
    if (!is_mounted) return ERR_NOT_MOUNTED;
    uint16_t parent;
    char name[11];
    int r = split_parent(p, &parent, name);
    if (r) return r;

    RawEntry e;
    Slot slot;
    r = find_in_dir(parent, name, &e, &slot);
    bool exists = r == OK;
    if (r && r != ERR_NOT_FOUND) return r;
    if (exists && (e.attr & ATTR_DIR)) return ERR_IS_DIR;
    if (exists && (e.attr & ATTR_READONLY)) return ERR_INVALID;

    uint32_t cb = cluster_bytes();
    uint32_t needed = (size + cb - 1) / cb;
    uint32_t available = count_free() + (exists ? chain_length(e.cluster) : 0);
    if (needed > available) return ERR_NO_SPACE;
    if (exists) free_chain(e.cluster);

    // Allocate and fill the cluster chain.
    const uint8_t* src = static_cast<const uint8_t*>(data);
    uint16_t first = 0, prev = 0;
    uint32_t done = 0;
    for (uint32_t i = 0; i < needed; ++i) {
        uint16_t c = 0;
        for (uint32_t k = 2; k < vol.clusters + 2; ++k) if (!fat[k]) { c = static_cast<uint16_t>(k); break; }
        if (!c) return ERR_NO_SPACE;
        fat_set(c, FAT_EOC);
        if (prev) fat_set(prev, c); else first = c;
        prev = c;
        for (uint32_t s = 0; s < vol.spc; ++s) {
            uint32_t n = size - done < SECTOR ? size - done : SECTOR;
            bool ok;
            if (n == SECTOR) ok = ata::write(cluster_lba(c) + s, 1, src + done);
            else { memset(sec, 0, SECTOR); memcpy(sec, src + done, n); ok = write_sec(cluster_lba(c) + s); }
            if (!ok) return ERR_IO;
            done += n;
        }
    }
    if (!fat_flush()) return ERR_IO;

    if (!exists) {
        memset(&e, 0, sizeof(e));
        memcpy(e.name, name, 11);
        Stamp now = stamp();
        e.cdate = e.adate = now.date;
        e.ctime = now.time;
    }
    e.attr = static_cast<uint8_t>((e.attr & ~ATTR_DIR) | ATTR_ARCHIVE);
    e.cluster = first;
    e.cluster_hi = 0;
    e.size = size;
    Stamp now = stamp();
    e.mdate = now.date;
    e.mtime = now.time;
    return exists ? write_slot(slot, e) : add_entry(parent, e, nullptr);
}

int mkdir(const char* p) {
    if (!is_mounted) return ERR_NOT_MOUNTED;
    uint16_t parent;
    char name[11];
    int r = split_parent(p, &parent, name);
    if (r) return r;
    r = find_in_dir(parent, name, nullptr, nullptr);
    if (r == OK) return ERR_EXISTS;
    if (r != ERR_NOT_FOUND) return r;

    uint16_t c = alloc_cluster();
    if (!c) return ERR_NO_SPACE;
    RawEntry e{};
    memcpy(e.name, name, 11);
    e.attr = ATTR_DIR;
    Stamp now = stamp();
    e.cdate = e.adate = e.mdate = now.date;
    e.ctime = e.mtime = now.time;
    e.cluster = c;

    memset(sec, 0, SECTOR);                       // "." and ".." in the new directory
    RawEntry* d = entries(sec);
    d[0] = e; memset(d[0].name, ' ', 11); d[0].name[0] = '.';
    d[1] = e; memset(d[1].name, ' ', 11); d[1].name[0] = d[1].name[1] = '.';
    d[1].cluster = parent;
    if (!write_sec(cluster_lba(c))) return ERR_IO;
    r = add_entry(parent, e, nullptr);
    if (r) { free_chain(c); fat_flush(); }
    return r;
}

int remove(const char* p) {
    if (!is_mounted) return ERR_NOT_MOUNTED;
    uint16_t parent;
    char name[11];
    int r = split_parent(p, &parent, name);
    if (r == ERR_BAD_NAME) return ERR_NOT_FOUND;
    if (r) return r;
    RawEntry e;
    r = find_in_dir(parent, name, &e, nullptr);
    if (r) return r;
    if (e.attr & ATTR_DIR) {
        bool empty = true;
        r = walk_dir(e.cluster, empty_cb, &empty);
        if (r < 0) return r;
        if (!empty) return ERR_NOT_EMPTY;
    }
    r = delete_entry(parent, name);
    if (r) return r;
    free_chain(e.cluster);
    return fat_flush() ? OK : ERR_IO;
}

int rename(const char* from, const char* to) {
    if (!is_mounted) return ERR_NOT_MOUNTED;
    uint16_t src_parent;
    char src_name[11];
    int r = split_parent(from, &src_parent, src_name);
    if (r == ERR_BAD_NAME) return ERR_NOT_FOUND;
    if (r) return r;
    RawEntry e;
    r = find_in_dir(src_parent, src_name, &e, nullptr);
    if (r) return r;

    // Moving into an existing directory keeps the name.
    char dest[path::MAX];
    strncpy(dest, to, path::MAX - 1);
    dest[path::MAX - 1] = 0;
    RawEntry target;
    if (lookup(dest, &target, nullptr) == OK) {
        if (!(target.attr & ATTR_DIR)) return ERR_EXISTS;
        if (!path::join(to, path::basename(from), dest)) return ERR_INVALID;
        if (lookup(dest, nullptr, nullptr) == OK) return ERR_EXISTS;
    }
    if (e.attr & ATTR_DIR) {                          // can't move a directory into itself
        size_t fl = strlen(from);
        if (!strncmp(dest, from, fl) && (dest[fl] == '/' || dest[fl] == 0)) return ERR_INVALID;
    }
    uint16_t dst_parent;
    char dst_name[11];
    r = split_parent(dest, &dst_parent, dst_name);
    if (r) return r;

    RawEntry moved = e;
    memcpy(moved.name, dst_name, 11);
    r = add_entry(dst_parent, moved, nullptr);
    if (r) return r;
    r = delete_entry(src_parent, src_name);
    if (r) return r;
    if ((e.attr & ATTR_DIR) && dst_parent != src_parent) {   // fix the ".." entry
        if (!read_sec(cluster_lba(e.cluster))) return ERR_IO;
        entries(sec)[1].cluster = dst_parent;
        if (!write_sec(cluster_lba(e.cluster))) return ERR_IO;
    }
    return OK;
}

} // namespace fs
