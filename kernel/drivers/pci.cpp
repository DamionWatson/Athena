#include "pci.h"
#include "../include/io.h"

namespace pci {

static inline void outl(uint16_t port, uint32_t v) { asm volatile("outl %0, %1" :: "a"(v), "Nd"(port)); }
static inline uint32_t inl(uint16_t port) { uint32_t v; asm volatile("inl %1, %0" : "=a"(v) : "Nd"(port)); return v; }

static uint32_t address(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off) {
    return 0x80000000u | (static_cast<uint32_t>(bus) << 16) | (static_cast<uint32_t>(dev) << 11) |
           (static_cast<uint32_t>(fn) << 8) | (off & 0xFC);
}

uint32_t read32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off) {
    outl(0xCF8, address(bus, dev, fn, off));
    return inl(0xCFC);
}

void write32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off, uint32_t v) {
    outl(0xCF8, address(bus, dev, fn, off));
    outl(0xCFC, v);
}

void scan(bool (*fn)(const Device& d, void* ctx), void* ctx) {
    for (int bus = 0; bus < 256; ++bus) {
        for (int dev = 0; dev < 32; ++dev) {
            for (int f = 0; f < 8; ++f) {
                uint32_t id = read32(bus, dev, f, 0);
                if ((id & 0xFFFF) == 0xFFFF) { if (f == 0) break; continue; }
                uint32_t cls = read32(bus, dev, f, 8);
                Device d{static_cast<uint8_t>(bus), static_cast<uint8_t>(dev), static_cast<uint8_t>(f),
                         static_cast<uint16_t>(id), static_cast<uint16_t>(id >> 16),
                         static_cast<uint8_t>(cls >> 24), static_cast<uint8_t>(cls >> 16), static_cast<uint8_t>(cls >> 8)};
                if (!fn(d, ctx)) return;
                if (f == 0 && !(read32(bus, dev, 0, 0x0C) & 0x00800000)) break;   // single-function device
            }
        }
    }
}

} // namespace pci
