#include "ata.h"
#include "../include/io.h"

namespace {
constexpr uint16_t IO = 0x1F0, CTRL = 0x3F6;
constexpr uint16_t REG_DATA = IO + 0, REG_ERROR = IO + 1, REG_COUNT = IO + 2,
                   REG_LBA0 = IO + 3, REG_LBA1 = IO + 4, REG_LBA2 = IO + 5,
                   REG_DRIVE = IO + 6, REG_STATUS = IO + 7, REG_CMD = IO + 7;
constexpr uint8_t ST_ERR = 0x01, ST_DRQ = 0x08, ST_DF = 0x20, ST_BSY = 0x80;
constexpr uint8_t CMD_READ = 0x20, CMD_WRITE = 0x30, CMD_FLUSH = 0xE7, CMD_IDENTIFY = 0xEC;

bool have_disk = false;
uint32_t sectors = 0;
char model_name[41];

void delay400() { for (int i = 0; i < 4; ++i) inb(CTRL); }

bool wait_not_busy() {
    for (uint32_t i = 0; i < 10000000; ++i)
        if (!(inb(REG_STATUS) & ST_BSY)) return true;
    return false;
}

bool wait_drq() {
    for (uint32_t i = 0; i < 10000000; ++i) {
        uint8_t s = inb(REG_STATUS);
        if (s & ST_BSY) continue;
        if (s & (ST_ERR | ST_DF)) return false;
        if (s & ST_DRQ) return true;
    }
    return false;
}

bool setup(uint32_t lba, uint8_t count, uint8_t cmd) {
    if (!wait_not_busy()) return false;
    outb(REG_DRIVE, static_cast<uint8_t>(0xE0 | ((lba >> 24) & 0x0F)));   // master, LBA mode
    delay400();
    outb(REG_COUNT, count);
    outb(REG_LBA0, lba & 0xFF);
    outb(REG_LBA1, (lba >> 8) & 0xFF);
    outb(REG_LBA2, (lba >> 16) & 0xFF);
    outb(REG_CMD, cmd);
    return true;
}
} // namespace

namespace ata {

bool init() {
    outb(CTRL, 0x02);                  // nIEN: no interrupts, we poll
    outb(REG_DRIVE, 0xA0);
    delay400();
    outb(REG_COUNT, 0); outb(REG_LBA0, 0); outb(REG_LBA1, 0); outb(REG_LBA2, 0);
    outb(REG_CMD, CMD_IDENTIFY);
    if (inb(REG_STATUS) == 0) return false;            // no device
    if (!wait_not_busy()) return false;
    if (inb(REG_LBA1) || inb(REG_LBA2)) return false;  // ATAPI/SATA signature, not ATA
    if (!wait_drq()) return false;
    uint16_t id[256];
    for (int i = 0; i < 256; ++i) id[i] = inw(REG_DATA);
    sectors = id[60] | (static_cast<uint32_t>(id[61]) << 16);
    for (int i = 0; i < 20; ++i) {                     // model string is byte-swapped
        model_name[i * 2] = static_cast<char>(id[27 + i] >> 8);
        model_name[i * 2 + 1] = static_cast<char>(id[27 + i] & 0xFF);
    }
    model_name[40] = 0;
    for (int i = 39; i >= 0 && model_name[i] == ' '; --i) model_name[i] = 0;
    have_disk = true;
    return true;
}

bool present() { return have_disk; }
uint32_t sector_count() { return sectors; }
const char* model() { return model_name; }

bool read(uint32_t lba, uint32_t count, void* buf) {
    if (!have_disk) return false;
    auto* p = static_cast<uint16_t*>(buf);
    while (count) {
        uint8_t n = count > 255 ? 255 : static_cast<uint8_t>(count);
        if (!setup(lba, n, CMD_READ)) return false;
        for (uint8_t s = 0; s < n; ++s) {
            delay400();
            if (!wait_drq()) return false;
            for (int i = 0; i < 256; ++i) *p++ = inw(REG_DATA);
        }
        lba += n; count -= n;
    }
    return true;
}

bool write(uint32_t lba, uint32_t count, const void* buf) {
    if (!have_disk) return false;
    auto* p = static_cast<const uint16_t*>(buf);
    while (count) {
        uint8_t n = count > 255 ? 255 : static_cast<uint8_t>(count);
        if (!setup(lba, n, CMD_WRITE)) return false;
        for (uint8_t s = 0; s < n; ++s) {
            delay400();
            if (!wait_drq()) return false;
            for (int i = 0; i < 256; ++i) outw(REG_DATA, *p++);
        }
        lba += n; count -= n;
    }
    outb(REG_CMD, CMD_FLUSH);
    return wait_not_busy() && !(inb(REG_STATUS) & (ST_ERR | ST_DF));
}

} // namespace ata
