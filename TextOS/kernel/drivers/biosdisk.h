#pragma once
#include <stdint.h>

// A disk read and written through the BIOS (INT 13h extensions), for when the
// kernel has no driver for the boot disk: typically a USB stick on a real PC,
// using the BIOS's legacy USB support. Registered as "bd0".
namespace biosdisk {
// Adds the BIOS drive (0x80 = first hard disk, which is what a USB stick
// usually boots as) if the BIOS supports extended disk access. True on success.
bool init(uint8_t drive);
}
