#pragma once
#include <stdint.h>

// ATA/IDE disk, PIO mode, 28-bit LBA, primary channel. Polled (IRQ14 disabled).
namespace ata {
constexpr uint32_t SECTOR = 512;
bool init();                      // detects the primary master disk
bool present();
uint32_t sector_count();
const char* model();
bool read(uint32_t lba, uint32_t count, void* buf);
bool write(uint32_t lba, uint32_t count, const void* buf);
}
