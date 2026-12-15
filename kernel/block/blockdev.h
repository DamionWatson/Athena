#pragma once
#include <stdint.h>

// A disk or a partition: something that reads and writes 512-byte sectors.
// LBAs are 32-bit (disks up to 2 TiB).
class BlockDevice {
public:
    static constexpr uint32_t SECTOR = 512;
    virtual ~BlockDevice() = default;
    virtual bool read(uint32_t lba, uint32_t count, void* buf) = 0;
    virtual bool write(uint32_t lba, uint32_t count, const void* buf) = 0;
    virtual uint32_t offset() const { return 0; }   // first sector on the physical disk
    uint32_t sectors = 0;
    char name[12] = {};       // "hd0", "sd1", "hd0p2"
    char model[41] = {};
};

// Registry of whole disks found at boot.
namespace blockdev {
constexpr int MAX_DISKS = 12;
void add(BlockDevice* d);
int count();
BlockDevice* get(int i);
BlockDevice* find(const char* name);
}
