#include "partition.h"
#include "../lib/string.h"
#include "../lib/console.h"
#include "../fs/vfs.h"
#include "../drivers/timer.h"

namespace {

constexpr uint32_t SECTOR = BlockDevice::SECTOR;
constexpr uint32_t ALIGN = 2048;                  // 1 MiB alignment for new partitions
constexpr uint32_t GPT_ENTRIES = 128, GPT_ENTRY_SIZE = 128;
constexpr uint32_t GPT_ARRAY_SECTORS = GPT_ENTRIES * GPT_ENTRY_SIZE / SECTOR;   // 32

struct __attribute__((packed)) MbrEntry {
    uint8_t status, chs_first[3], type, chs_last[3];
    uint32_t lba, count;
};

struct __attribute__((packed)) GptHeader {
    char signature[8];
    uint32_t revision, header_size, header_crc, reserved;
    uint64_t current_lba, backup_lba, first_usable, last_usable;
    uint8_t disk_guid[16];
    uint64_t entries_lba;
    uint32_t num_entries, entry_size, entries_crc;
};

struct __attribute__((packed)) GptEntry {
    uint8_t type[16], unique[16];
    uint64_t first, last, attrs;
    uint16_t name[36];
};

// GPT type GUIDs in on-disk byte order.
const uint8_t GUID_BASIC_DATA[16] = {0xA2,0xA0,0xD0,0xEB,0xE5,0xB9,0x33,0x44,0x87,0xC0,0x68,0xB6,0xB7,0x26,0x99,0xC7};
const uint8_t GUID_LINUX_DATA[16] = {0xAF,0x3D,0xC6,0x0F,0x83,0x84,0x72,0x47,0x8E,0x79,0x3D,0x69,0xD8,0x47,0x7D,0xE4};
const uint8_t GUID_EFI_SYSTEM[16] = {0x28,0x73,0x2A,0xC1,0x1F,0xF8,0xD2,0x11,0xBA,0x4B,0x00,0xA0,0xC9,0x3E,0xC9,0x3B};
const uint8_t GUID_MS_RESERVED[16] = {0x16,0xE3,0xC9,0xE3,0x5C,0x0B,0xB8,0x4D,0x81,0x7D,0xF9,0x2D,0xF0,0x02,0x15,0xAE};

uint32_t crc_table[256];
bool crc_ready = false;

uint32_t crc32(const void* data, uint32_t len) {
    if (!crc_ready) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            crc_table[i] = c;
        }
        crc_ready = true;
    }
    uint32_t c = 0xFFFFFFFFu;
    const auto* p = static_cast<const uint8_t*>(data);
    for (uint32_t i = 0; i < len; ++i) c = crc_table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

uint32_t rng_state = 0;
uint32_t rand32() {
    if (!rng_state) {
        uint32_t lo, hi;
        asm volatile("rdtsc" : "=a"(lo), "=d"(hi));
        rng_state = lo ^ (hi << 7) ^ (timer::ticks() * 2654435761u) ^ 0x9E3779B9u;
    }
    rng_state ^= rng_state << 13; rng_state ^= rng_state >> 17; rng_state ^= rng_state << 5;
    return rng_state;
}

void random_guid(uint8_t g[16]) {
    for (int i = 0; i < 16; i += 4) { uint32_t r = rand32(); memcpy(g + i, &r, 4); }
    g[7] = static_cast<uint8_t>((g[7] & 0x0F) | 0x40);   // version 4
    g[8] = static_cast<uint8_t>((g[8] & 0x3F) | 0x80);   // variant
}

bool is_zero(const uint8_t* p, int n) { for (int i = 0; i < n; ++i) if (p[i]) return false; return true; }

// A boot sector of a file system directly on the disk (no partition table)?
bool looks_like_vbr(const uint8_t* s) {
    if (!memcmp(s + 3, "NTFS    ", 8) || !memcmp(s + 3, "EXFAT   ", 8)) return true;
    bool jump = s[0] == 0xEB || s[0] == 0xE9;
    uint16_t bps = static_cast<uint16_t>(s[11] | (s[12] << 8));
    return jump && bps == 512 && (!memcmp(s + 54, "FAT", 3) || !memcmp(s + 82, "FAT", 3));
}

partition::Partition* make(BlockDevice* disk, int number, uint32_t start, uint32_t count) {
    auto* p = new partition::Partition(disk, number, start, count);
    if (number == 0) strcpy(p->name, disk->name);
    else ksnprintf(p->name, sizeof(p->name), "%sp%d", disk->name, number);
    strcpy(p->model, disk->model);
    return p;
}

void add_part(partition::Table* t, partition::Partition* p) {
    if (t->count < partition::MAX_PER_DISK) t->parts[t->count++] = p; else delete p;
}

bool is_extended(uint8_t type) { return type == 0x05 || type == 0x0F || type == 0x85; }

void scan_logical(BlockDevice* disk, uint32_t ext_start, partition::Table* t) {
    uint8_t s[SECTOR];
    uint32_t ebr = ext_start;
    for (int n = 5; n < 5 + partition::MAX_PER_DISK; ++n) {
        if (!disk->read(ebr, 1, s) || s[510] != 0x55 || s[511] != 0xAA) return;
        const auto* e = reinterpret_cast<const MbrEntry*>(s + 0x1BE);
        if (e[0].type && e[0].count) {
            auto* p = make(disk, n, ebr + e[0].lba, e[0].count);
            p->mbr_type = e[0].type;
            add_part(t, p);
        }
        if (!is_extended(e[1].type) || !e[1].lba) return;
        ebr = ext_start + e[1].lba;
    }
}

bool read_gpt(BlockDevice* disk, uint32_t header_lba, GptHeader* h, GptEntry* entries) {
    uint8_t s[SECTOR];
    if (!disk->read(header_lba, 1, s)) return false;
    memcpy(h, s, sizeof(GptHeader));
    if (memcmp(h->signature, "EFI PART", 8) || h->header_size < 92 || h->header_size > SECTOR) return false;
    uint32_t crc = h->header_crc;
    reinterpret_cast<GptHeader*>(s)->header_crc = 0;
    if (crc32(s, h->header_size) != crc) return false;
    if (h->entry_size != GPT_ENTRY_SIZE || h->num_entries > GPT_ENTRIES || h->entries_lba >> 32) return false;
    memset(entries, 0, GPT_ENTRIES * GPT_ENTRY_SIZE);
    if (!disk->read(static_cast<uint32_t>(h->entries_lba), GPT_ARRAY_SECTORS, entries)) return false;
    return crc32(entries, h->num_entries * GPT_ENTRY_SIZE) == h->entries_crc;
}

// Writes primary and backup GPT (headers + entry arrays) from an entry array.
bool write_gpt(BlockDevice* disk, const uint8_t disk_guid[16], GptEntry* entries) {
    uint32_t last = disk->sectors - 1;
    GptHeader h{};
    memcpy(h.signature, "EFI PART", 8);
    h.revision = 0x00010000;
    h.header_size = 92;
    h.first_usable = 2 + GPT_ARRAY_SECTORS;
    h.last_usable = last - 1 - GPT_ARRAY_SECTORS;
    memcpy(h.disk_guid, disk_guid, 16);
    h.num_entries = GPT_ENTRIES;
    h.entry_size = GPT_ENTRY_SIZE;
    h.entries_crc = crc32(entries, GPT_ENTRIES * GPT_ENTRY_SIZE);

    uint8_t s[SECTOR];
    for (int copy = 0; copy < 2; ++copy) {
        h.current_lba = copy ? last : 1;
        h.backup_lba = copy ? 1 : last;
        h.entries_lba = copy ? last - GPT_ARRAY_SECTORS : 2;
        h.header_crc = 0;
        memset(s, 0, SECTOR);
        memcpy(s, &h, sizeof(h));
        reinterpret_cast<GptHeader*>(s)->header_crc = crc32(s, 92);
        if (!disk->write(static_cast<uint32_t>(h.entries_lba), GPT_ARRAY_SECTORS, entries)) return false;
        if (!disk->write(static_cast<uint32_t>(h.current_lba), 1, s)) return false;
    }
    return true;
}

bool write_protective_mbr(BlockDevice* disk) {
    uint8_t s[SECTOR];
    if (!disk->read(0, 1, s)) return false;
    memset(s + 0x1BE, 0, 64);                       // keep any boot code, replace the table
    auto* e = reinterpret_cast<MbrEntry*>(s + 0x1BE);
    e[0].type = 0xEE;
    e[0].chs_first[1] = 0x02;
    e[0].chs_last[0] = e[0].chs_last[1] = e[0].chs_last[2] = 0xFF;
    e[0].lba = 1;
    e[0].count = disk->sectors - 1;
    s[510] = 0x55; s[511] = 0xAA;
    return disk->write(0, 1, s);
}

// Finds a free area: the first one that fits `size`, or the largest when size == 0.
// `used` holds [start, end) ranges (unsorted); [lo, hi) is the usable area.
bool find_gap(uint32_t lo, uint32_t hi, uint32_t (*used)[2], int nused, uint32_t size,
              uint32_t* out_start, uint32_t* out_count) {
    for (int i = 1; i < nused; ++i)                 // sort ranges by start
        for (int j = i; j > 0 && used[j][0] < used[j - 1][0]; --j) {
            uint32_t a = used[j][0], b = used[j][1];
            used[j][0] = used[j - 1][0]; used[j][1] = used[j - 1][1];
            used[j - 1][0] = a; used[j - 1][1] = b;
        }
    uint32_t best_start = 0, best_count = 0;
    uint32_t cursor = lo;
    for (int i = 0; i <= nused; ++i) {
        uint32_t gap_end = i < nused ? used[i][0] : hi;
        uint32_t start = (cursor + ALIGN - 1) / ALIGN * ALIGN;
        if (gap_end > start) {
            uint32_t avail = gap_end - start;
            if (size && avail >= size) { *out_start = start; *out_count = size; return true; }
            if (!size && avail > best_count) { best_start = start; best_count = avail; }
        }
        if (i < nused && used[i][1] > cursor) cursor = used[i][1];
    }
    if (!size && best_count) { *out_start = best_start; *out_count = best_count; return true; }
    return false;
}

uint8_t mbr_type_for(partition::Kind k) {
    switch (k) {
        case partition::Kind::FAT16: return 0x06;
        case partition::Kind::FAT32: return 0x0C;
        case partition::Kind::NTFS: case partition::Kind::EXFAT: return 0x07;
        case partition::Kind::LINUX: return 0x83;
        default: return 0xDA;
    }
}

} // namespace

namespace partition {

Partition::Partition(BlockDevice* d, int n, uint32_t s, uint32_t c) : disk(d), number(n), start(s) {
    sectors = c;
}

bool Partition::read(uint32_t lba, uint32_t count, void* buf) {
    if (lba + count < lba || lba + count > sectors) return false;
    return disk->read(start + lba, count, buf);
}

bool Partition::write(uint32_t lba, uint32_t count, const void* buf) {
    if (lba + count < lba || lba + count > sectors) return false;
    return disk->write(start + lba, count, buf);
}

void scan(BlockDevice* disk, Table* t) {
    t->scheme = Scheme::NONE;
    t->count = 0;
    uint8_t s[SECTOR];
    if (!disk->read(0, 1, s) || s[510] != 0x55 || s[511] != 0xAA) return;

    if (looks_like_vbr(s)) {
        t->scheme = Scheme::WHOLE_DISK;
        add_part(t, make(disk, 0, 0, disk->sectors));
        return;
    }
    const auto* e = reinterpret_cast<const MbrEntry*>(s + 0x1BE);
    bool protective = false;
    for (int i = 0; i < 4; ++i) protective |= e[i].type == 0xEE;

    if (protective) {
        auto* h = new GptHeader;
        auto* entries = new GptEntry[GPT_ENTRIES];
        bool ok = read_gpt(disk, 1, h, entries) || read_gpt(disk, disk->sectors - 1, h, entries);
        if (ok) {
            t->scheme = Scheme::GPT;
            for (uint32_t i = 0; i < h->num_entries; ++i) {
                const GptEntry& g = entries[i];
                if (is_zero(g.type, 16) || g.first >> 32 || g.last >> 32 || g.last < g.first) continue;
                auto* p = make(disk, static_cast<int>(i + 1), static_cast<uint32_t>(g.first),
                               static_cast<uint32_t>(g.last - g.first + 1));
                memcpy(p->type_guid, g.type, 16);
                for (int k = 0; k < 36 && g.name[k]; ++k) p->label[k] = g.name[k] < 128 ? static_cast<char>(g.name[k]) : '?';
                add_part(t, p);
            }
        }
        delete h;
        delete[] entries;
        return;
    }

    t->scheme = Scheme::MBR;
    MbrEntry copy[4];
    memcpy(copy, e, sizeof(copy));
    for (int i = 0; i < 4; ++i) {
        if (!copy[i].type || !copy[i].count) continue;
        if (is_extended(copy[i].type)) { scan_logical(disk, copy[i].lba, t); continue; }
        auto* p = make(disk, i + 1, copy[i].lba, copy[i].count);
        p->mbr_type = copy[i].type;
        add_part(t, p);
    }
}

void release(Table* t) {
    for (int i = 0; i < t->count; ++i) delete t->parts[i];
    t->count = 0;
}

int create_table(BlockDevice* disk, Scheme scheme) {
    if (disk->sectors < 4 * ALIGN) return fs::ERR_NO_SPACE;
    uint8_t s[SECTOR];
    // Wipe the start and the end of the disk (old MBR/GPT and file system signatures).
    memset(s, 0, SECTOR);
    for (uint32_t i = 0; i < 64; ++i) if (!disk->write(i, 1, s)) return fs::ERR_IO;
    for (uint32_t i = disk->sectors - 64; i < disk->sectors; ++i) if (!disk->write(i, 1, s)) return fs::ERR_IO;

    if (scheme == Scheme::MBR) {
        uint32_t sig = rand32();
        memcpy(s + 0x1B8, &sig, 4);
        s[510] = 0x55; s[511] = 0xAA;
        return disk->write(0, 1, s) ? fs::OK : fs::ERR_IO;
    }
    if (scheme == Scheme::GPT) {
        if (!write_protective_mbr(disk)) return fs::ERR_IO;
        auto* entries = new GptEntry[GPT_ENTRIES];
        memset(entries, 0, GPT_ENTRIES * GPT_ENTRY_SIZE);
        uint8_t guid[16];
        random_guid(guid);
        bool ok = write_gpt(disk, guid, entries);
        delete[] entries;
        return ok ? fs::OK : fs::ERR_IO;
    }
    return fs::ERR_INVALID;
}

int add(BlockDevice* disk, uint32_t size, Kind kind, int* number) {
    uint8_t s[SECTOR];
    Table t;
    scan(disk, &t);
    Scheme scheme = t.scheme;
    release(&t);

    if (scheme == Scheme::MBR) {
        if (!disk->read(0, 1, s)) return fs::ERR_IO;
        auto* e = reinterpret_cast<MbrEntry*>(s + 0x1BE);
        uint32_t used[4][2];
        int nused = 0, slot = -1;
        for (int i = 0; i < 4; ++i) {
            if (e[i].type && e[i].count) { used[nused][0] = e[i].lba; used[nused][1] = e[i].lba + e[i].count; ++nused; }
            else if (slot < 0) slot = i;
        }
        if (slot < 0) return fs::ERR_NO_SPACE;                 // 4 primary partitions already
        uint32_t start, count;
        if (!find_gap(1, disk->sectors, used, nused, size, &start, &count)) return fs::ERR_NO_SPACE;
        MbrEntry& n = e[slot];
        memset(&n, 0, sizeof(n));
        n.type = mbr_type_for(kind);
        n.chs_first[0] = n.chs_first[1] = n.chs_first[2] = 0xFE;   // "use LBA"
        n.chs_last[0] = n.chs_last[1] = n.chs_last[2] = 0xFF;
        n.lba = start;
        n.count = count;
        if (!disk->write(0, 1, s)) return fs::ERR_IO;
        *number = slot + 1;
        return fs::OK;
    }

    if (scheme == Scheme::GPT) {
        auto* h = new GptHeader;
        auto* entries = new GptEntry[GPT_ENTRIES];
        int r = fs::OK;
        if (!read_gpt(disk, 1, h, entries) && !read_gpt(disk, disk->sectors - 1, h, entries)) r = fs::ERR_IO;
        int slot = -1, nused = 0;
        auto* used = new uint32_t[GPT_ENTRIES][2];
        for (uint32_t i = 0; r == fs::OK && i < GPT_ENTRIES; ++i) {
            if (is_zero(entries[i].type, 16)) { if (slot < 0) slot = static_cast<int>(i); continue; }
            used[nused][0] = static_cast<uint32_t>(entries[i].first);
            used[nused][1] = static_cast<uint32_t>(entries[i].last + 1);
            ++nused;
        }
        uint32_t start = 0, count = 0;
        if (r == fs::OK && slot < 0) r = fs::ERR_NO_SPACE;
        if (r == fs::OK && !find_gap(static_cast<uint32_t>(h->first_usable), static_cast<uint32_t>(h->last_usable + 1),
                                     used, nused, size, &start, &count)) r = fs::ERR_NO_SPACE;
        if (r == fs::OK) {
            GptEntry& g = entries[slot];
            memset(&g, 0, sizeof(g));
            memcpy(g.type, kind == Kind::LINUX ? GUID_LINUX_DATA : GUID_BASIC_DATA, 16);
            random_guid(g.unique);
            g.first = start;
            g.last = start + count - 1;
            const char* label = kind == Kind::LINUX ? "Linux data" : "Basic data partition";
            for (int k = 0; label[k] && k < 36; ++k) g.name[k] = static_cast<uint8_t>(label[k]);
            if (!write_gpt(disk, h->disk_guid, entries)) r = fs::ERR_IO;
            *number = slot + 1;
        }
        delete h;
        delete[] entries;
        delete[] used;
        return r;
    }
    return fs::ERR_INVALID;                                    // no partition table: run mklabel first
}

int remove(BlockDevice* disk, int number) {
    Table t;
    scan(disk, &t);
    Scheme scheme = t.scheme;
    release(&t);
    if (scheme == Scheme::MBR) {
        if (number < 1 || number > 4) return number > 4 ? fs::ERR_INVALID : fs::ERR_NOT_FOUND;
        uint8_t s[SECTOR];
        if (!disk->read(0, 1, s)) return fs::ERR_IO;
        auto* e = reinterpret_cast<MbrEntry*>(s + 0x1BE);
        if (!e[number - 1].type) return fs::ERR_NOT_FOUND;
        memset(&e[number - 1], 0, sizeof(MbrEntry));
        return disk->write(0, 1, s) ? fs::OK : fs::ERR_IO;
    }
    if (scheme == Scheme::GPT) {
        if (number < 1 || number > static_cast<int>(GPT_ENTRIES)) return fs::ERR_NOT_FOUND;
        auto* h = new GptHeader;
        auto* entries = new GptEntry[GPT_ENTRIES];
        int r = fs::OK;
        if (!read_gpt(disk, 1, h, entries) && !read_gpt(disk, disk->sectors - 1, h, entries)) r = fs::ERR_IO;
        else if (is_zero(entries[number - 1].type, 16)) r = fs::ERR_NOT_FOUND;
        else {
            memset(&entries[number - 1], 0, sizeof(GptEntry));
            if (!write_gpt(disk, h->disk_guid, entries)) r = fs::ERR_IO;
        }
        delete h;
        delete[] entries;
        return r;
    }
    return fs::ERR_INVALID;
}

int set_mbr_type(BlockDevice* disk, int number, uint8_t type) {
    if (number < 1 || number > 4) return fs::OK;
    uint8_t s[SECTOR];
    if (!disk->read(0, 1, s)) return fs::ERR_IO;
    auto* e = reinterpret_cast<MbrEntry*>(s + 0x1BE);
    bool protective = false;
    for (int i = 0; i < 4; ++i) protective |= e[i].type == 0xEE;
    if (protective || !e[number - 1].type || e[number - 1].type == type) return fs::OK;
    e[number - 1].type = type;
    return disk->write(0, 1, s) ? fs::OK : fs::ERR_IO;
}

const char* scheme_name(Scheme s) {
    switch (s) {
        case Scheme::MBR: return "MBR";
        case Scheme::GPT: return "GPT";
        case Scheme::WHOLE_DISK: return "none (whole disk)";
        default: return "none";
    }
}

const char* type_name(const Partition* p) {
    if (p->number == 0) return "whole disk";
    if (!is_zero(p->type_guid, 16)) {
        if (!memcmp(p->type_guid, GUID_BASIC_DATA, 16)) return "Basic data";
        if (!memcmp(p->type_guid, GUID_LINUX_DATA, 16)) return "Linux data";
        if (!memcmp(p->type_guid, GUID_EFI_SYSTEM, 16)) return "EFI system";
        if (!memcmp(p->type_guid, GUID_MS_RESERVED, 16)) return "MS reserved";
        return "GPT (other)";
    }
    switch (p->mbr_type) {
        case 0x01: return "FAT12";
        case 0x04: case 0x06: case 0x0E: return "FAT16";
        case 0x0B: case 0x0C: return "FAT32";
        case 0x07: return "NTFS/exFAT";
        case 0x27: return "Recovery";
        case 0x82: return "Linux swap";
        case 0x83: return "Linux";
        case 0xEF: return "EFI system";
        default: return "other";
    }
}

bool parse_kind(const char* s, Kind* out) {
    if (!strcmp(s, "fat16")) *out = Kind::FAT16;
    else if (!strcmp(s, "fat32")) *out = Kind::FAT32;
    else if (!strcmp(s, "ntfs")) *out = Kind::NTFS;
    else if (!strcmp(s, "exfat")) *out = Kind::EXFAT;
    else if (!strcmp(s, "linux")) *out = Kind::LINUX;
    else return false;
    return true;
}

} // namespace partition
