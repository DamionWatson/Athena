#pragma once
#include <stdint.h>

// PCI configuration space access (mechanism #1, ports 0xCF8/0xCFC).
namespace pci {
uint32_t read32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off);
void write32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off, uint32_t v);

struct Device { uint8_t bus, dev, fn; uint16_t vendor, device; uint8_t cls, subcls, progif; };
// Calls fn for every PCI function present; fn returns false to stop.
void scan(bool (*fn)(const Device& d, void* ctx), void* ctx);
}
