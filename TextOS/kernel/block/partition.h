#pragma once
#include <stdint.h>
#include "blockdev.h"

// Partition tables: MBR (primary + logical partitions) and GPT.
// A partition is exposed as a BlockDevice whose LBA 0 is the partition's first sector.
namespace partition {

enum class Scheme { NONE, MBR, GPT, WHOLE_DISK };   // WHOLE_DISK: a file system with no table

// Partition kinds the tools can create (maps to an MBR type byte and a GPT type GUID).
enum class Kind { FAT16, FAT32, NTFS, EXFAT, LINUX, OTHER };

class Partition : public BlockDevice {
public:
    Partition(BlockDevice* disk, int number, uint32_t start, uint32_t count);
    bool read(uint32_t lba, uint32_t count, void* buf) override;
    bool write(uint32_t lba, uint32_t count, const void* buf) override;
    uint32_t offset() const override { return start; }
    BlockDevice* disk;
    int number;               // 1-4 primary / 5+ logical (MBR), 1-128 (GPT), 0 whole disk
    uint32_t start;
    uint8_t mbr_type = 0;
    uint8_t type_guid[16] = {};
    char label[37] = {};      // GPT partition name (ASCII)
};

constexpr int MAX_PER_DISK = 32;

struct Table {
    Scheme scheme = Scheme::NONE;
    int count = 0;
    Partition* parts[MAX_PER_DISK] = {};
};

// Reads the partition table of a disk. Allocates Partition objects (free with release()).
void scan(BlockDevice* disk, Table* out);
void release(Table* t);

// Editing. All return fs-style error codes (0 = OK, see fs::Error).
int create_table(BlockDevice* disk, Scheme scheme);               // wipes the old table
// size_sectors == 0 means "largest free area". Returns the new partition number in *number.
int add(BlockDevice* disk, uint32_t size_sectors, Kind kind, int* number);
int remove(BlockDevice* disk, int number);
int set_mbr_type(BlockDevice* disk, int number, uint8_t type);   // no-op on GPT disks

const char* scheme_name(Scheme s);
const char* type_name(const Partition* p);
bool parse_kind(const char* s, Kind* out);
}
