#include "biosdisk.h"
#include "../arch/bios.h"
#include "../block/blockdev.h"
#include "../lib/console.h"
#include "../lib/string.h"

namespace {

struct __attribute__((packed)) Dap {
    uint8_t size, zero;
    uint16_t count;
    uint16_t offset, segment;
    uint64_t lba;
};

struct __attribute__((packed)) DriveParams {
    uint16_t size, flags;
    uint32_t cylinders, heads, spt;
    uint64_t sectors;
    uint16_t bytes_per_sector;
};

constexpr uint32_t CHUNK = bios::BUFFER_SIZE / BlockDevice::SECTOR;

class BiosDisk : public BlockDevice {
public:
    explicit BiosDisk(uint8_t drive) : drive_(drive) {}
    bool read(uint32_t lba, uint32_t count, void* buf) override { return transfer(lba, count, buf, false); }
    bool write(uint32_t lba, uint32_t count, const void* buf) override {
        return transfer(lba, count, const_cast<void*>(buf), true);
    }

private:
    uint8_t drive_;

    bool io(uint32_t lba, uint32_t count, bool write) {
        for (int attempt = 0; attempt < 3; ++attempt) {
            auto* dap = bios::low<volatile Dap>(bios::DAP_ADDR);
            dap->size = 16; dap->zero = 0;
            dap->count = static_cast<uint16_t>(count);
            dap->offset = bios::BUFFER & 0xF;
            dap->segment = static_cast<uint16_t>(bios::BUFFER >> 4);
            dap->lba = lba;
            bios::Regs r{};
            r.eax = write ? 0x4300 : 0x4200;            // extended write (no verify) / read
            r.edx = drive_;
            r.esi = bios::DAP_ADDR;
            bios::call(0x13, r);
            if (!r.carry() && ((r.eax >> 8) & 0xFF) == 0) return true;
            bios::Regs reset{};                           // reset the drive and try again
            reset.edx = drive_;
            bios::call(0x13, reset);
        }
        return false;
    }

    bool transfer(uint32_t lba, uint32_t count, void* buf, bool write) {
        auto* p = static_cast<uint8_t*>(buf);
        auto* low = bios::low<uint8_t>(bios::BUFFER);
        while (count) {
            uint32_t n = count < CHUNK ? count : CHUNK;
            if (write) memcpy(low, p, n * SECTOR);
            if (!io(lba, n, write)) return false;
            if (!write) memcpy(p, low, n * SECTOR);
            p += n * SECTOR;
            lba += n;
            count -= n;
        }
        return true;
    }
};

} // namespace

namespace biosdisk {

bool init(uint8_t drive) {
    if (drive < 0x80) return false;                       // floppies are not supported
    bios::Regs r{};
    r.eax = 0x4100;                                       // extensions present?
    r.ebx = 0x55AA;
    r.edx = drive;
    bios::call(0x13, r);
    if (r.carry() || (r.ebx & 0xFFFF) != 0xAA55) return false;

    auto* params = bios::low<volatile DriveParams>(bios::DAP_ADDR);
    memset(const_cast<DriveParams*>(params), 0, sizeof(DriveParams));
    params->size = 0x1E;
    r = bios::Regs{};
    r.eax = 0x4800;                                       // get drive parameters
    r.edx = drive;
    r.esi = bios::DAP_ADDR;
    bios::call(0x13, r);
    if (r.carry()) return false;
    uint32_t bps = params->bytes_per_sector;
    uint64_t sectors = params->sectors;
    if (bps && bps != BlockDevice::SECTOR) return false;

    auto* d = new BiosDisk(drive);
    if (!d) return false;
    d->sectors = sectors > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(sectors);
    strcpy(d->name, "bd0");
    ksnprintf(d->model, sizeof(d->model), "BIOS disk 0x%02x (e.g. USB)", drive);
    if (d->sectors == 0) {                                // some BIOSes report 0: read the MBR at least
        uint8_t mbr[512];
        if (!d->read(0, 1, mbr)) { delete d; return false; }
        d->sectors = 0xFFFFFFFFu;
    }
    blockdev::add(d);
    return true;
}

} // namespace biosdisk
