#include "ata.h"
#include "../block/blockdev.h"
#include "../include/io.h"
#include "../lib/string.h"
#include "../lib/console.h"

namespace {

constexpr uint8_t ST_ERR = 0x01, ST_DRQ = 0x08, ST_DF = 0x20, ST_BSY = 0x80;
constexpr uint8_t CMD_READ = 0x20, CMD_READ_EXT = 0x24, CMD_WRITE = 0x30, CMD_WRITE_EXT = 0x34,
                  CMD_FLUSH = 0xE7, CMD_FLUSH_EXT = 0xEA, CMD_IDENTIFY = 0xEC;

class AtaDisk : public BlockDevice {
public:
    AtaDisk(uint16_t io, uint16_t ctrl, bool slave) : io_(io), ctrl_(ctrl), slave_(slave) {}

    bool identify() {
        outb(ctrl_, 0x02);                                 // nIEN: we poll
        select(0);
        outb(io_ + 2, 0); outb(io_ + 3, 0); outb(io_ + 4, 0); outb(io_ + 5, 0);
        outb(io_ + 7, CMD_IDENTIFY);
        uint8_t st = inb(io_ + 7);
        if (st == 0 || st == 0xFF) return false;           // nothing there / floating bus
        if (!wait_not_busy()) return false;
        if (inb(io_ + 4) || inb(io_ + 5)) return false;    // ATAPI (CD-ROM) or SATA bridge signature
        if (!wait_drq()) return false;
        uint16_t id[256];
        for (int i = 0; i < 256; ++i) id[i] = inw(io_);
        lba48_ = id[83] & (1 << 10);
        uint32_t lba28 = id[60] | (static_cast<uint32_t>(id[61]) << 16);
        uint64_t big = lba48_ ? (id[100] | (static_cast<uint64_t>(id[101]) << 16) |
                                 (static_cast<uint64_t>(id[102]) << 32)) : lba28;
        sectors = big > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(big);
        for (int i = 0; i < 20; ++i) {                     // model string is byte-swapped
            model[i * 2] = static_cast<char>(id[27 + i] >> 8);
            model[i * 2 + 1] = static_cast<char>(id[27 + i] & 0xFF);
        }
        model[40] = 0;
        for (int i = 39; i >= 0 && model[i] == ' '; --i) model[i] = 0;
        return sectors != 0;
    }

    bool read(uint32_t lba, uint32_t count, void* buf) override {
        auto* p = static_cast<uint16_t*>(buf);
        while (count) {
            uint32_t n = count > 128 ? 128 : count;
            if (!command(lba, n, false)) return false;
            for (uint32_t s = 0; s < n; ++s) {
                delay400();
                if (!wait_drq()) return false;
                for (int i = 0; i < 256; ++i) *p++ = inw(io_);
            }
            lba += n; count -= n;
        }
        return true;
    }

    bool write(uint32_t lba, uint32_t count, const void* buf) override {
        auto* p = static_cast<const uint16_t*>(buf);
        while (count) {
            uint32_t n = count > 128 ? 128 : count;
            if (!command(lba, n, true)) return false;
            for (uint32_t s = 0; s < n; ++s) {
                delay400();
                if (!wait_drq()) return false;
                for (int i = 0; i < 256; ++i) outw(io_, *p++);
            }
            lba += n; count -= n;
        }
        outb(io_ + 7, lba48_ ? CMD_FLUSH_EXT : CMD_FLUSH);
        return wait_not_busy() && !(inb(io_ + 7) & (ST_ERR | ST_DF));
    }

private:
    uint16_t io_, ctrl_;
    bool slave_, lba48_ = false;

    void delay400() { for (int i = 0; i < 4; ++i) inb(ctrl_); }
    void select(uint8_t lba_high) {
        outb(io_ + 6, static_cast<uint8_t>(0xA0 | 0x40 * (lba_high != 0xFF) | (slave_ ? 0x10 : 0) | (lba_high & 0x0F)));
        delay400();
    }
    bool wait_not_busy() {
        for (uint32_t i = 0; i < 5000000; ++i) if (!(inb(io_ + 7) & ST_BSY)) return true;
        return false;
    }
    bool wait_drq() {
        for (uint32_t i = 0; i < 5000000; ++i) {
            uint8_t s = inb(io_ + 7);
            if (s & ST_BSY) continue;
            if (s & (ST_ERR | ST_DF)) return false;
            if (s & ST_DRQ) return true;
        }
        return false;
    }
    bool command(uint32_t lba, uint32_t n, bool write) {
        if (lba + n < lba || lba + n > sectors) return false;      // out of range
        if (!wait_not_busy()) return false;
        bool ext = lba48_ && (lba + n > 0x0FFFFFFF || n > 255);
        if (ext) {
            outb(io_ + 6, static_cast<uint8_t>(0x40 | (slave_ ? 0x10 : 0)));
            delay400();
            outb(io_ + 2, static_cast<uint8_t>(n >> 8));
            outb(io_ + 3, static_cast<uint8_t>(lba >> 24));
            outb(io_ + 4, 0); outb(io_ + 5, 0);                    // LBA bits 32..47
            outb(io_ + 2, static_cast<uint8_t>(n));
            outb(io_ + 3, static_cast<uint8_t>(lba));
            outb(io_ + 4, static_cast<uint8_t>(lba >> 8));
            outb(io_ + 5, static_cast<uint8_t>(lba >> 16));
            outb(io_ + 7, write ? CMD_WRITE_EXT : CMD_READ_EXT);
        } else {
            outb(io_ + 6, static_cast<uint8_t>(0xE0 | (slave_ ? 0x10 : 0) | ((lba >> 24) & 0x0F)));
            delay400();
            outb(io_ + 2, static_cast<uint8_t>(n));                // 0 would mean 256; n <= 128 here
            outb(io_ + 3, static_cast<uint8_t>(lba));
            outb(io_ + 4, static_cast<uint8_t>(lba >> 8));
            outb(io_ + 5, static_cast<uint8_t>(lba >> 16));
            outb(io_ + 7, write ? CMD_WRITE : CMD_READ);
        }
        return true;
    }
};

} // namespace

namespace ata {

int init() {
    struct Pos { uint16_t io, ctrl; bool slave; };
    const Pos positions[4] = {{0x1F0, 0x3F6, false}, {0x1F0, 0x3F6, true},
                              {0x170, 0x376, false}, {0x170, 0x376, true}};
    int found = 0;
    for (int i = 0; i < 4; ++i) {
        if (inb(positions[i].io + 7) == 0xFF) continue;    // no controller on this channel
        auto* d = new AtaDisk(positions[i].io, positions[i].ctrl, positions[i].slave);
        if (!d || !d->identify()) { delete d; continue; }
        d->name[0] = 'h'; d->name[1] = 'd'; d->name[2] = static_cast<char>('0' + found); d->name[3] = 0;
        blockdev::add(d);
        ++found;
    }
    return found;
}

} // namespace ata
