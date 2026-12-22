#include "ramdisk.h"
#include "../block/blockdev.h"
#include "../lib/string.h"

namespace {

class RamDisk : public BlockDevice {
public:
    explicit RamDisk(uint8_t* base) : base_(base) {}
    bool read(uint32_t lba, uint32_t count, void* buf) override {
        if (lba + count > sectors || lba + count < lba) return false;
        memcpy(buf, base_ + lba * SECTOR, count * SECTOR);
        return true;
    }
    bool write(uint32_t lba, uint32_t count, const void* buf) override {
        if (lba + count > sectors || lba + count < lba) return false;
        memcpy(base_ + lba * SECTOR, buf, count * SECTOR);
        return true;
    }
private:
    uint8_t* base_;
};

} // namespace

namespace ramdisk {

bool init(uint32_t base, uint32_t bytes) {
    if (!base || bytes < BlockDevice::SECTOR) return false;
    auto* d = new RamDisk(reinterpret_cast<uint8_t*>(base));
    if (!d) return false;
    d->sectors = bytes / BlockDevice::SECTOR;
    strcpy(d->name, "rd0");
    strcpy(d->model, "copy of the boot disk in memory");
    blockdev::add(d);
    return true;
}

} // namespace ramdisk
