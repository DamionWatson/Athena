#pragma once
#include <stdint.h>

// A disk held in memory: the copy of the TextOS boot disk that the UEFI loader
// read before starting the kernel. Used when the kernel has no driver for the
// real boot disk (a USB stick). Changes stay in memory until power-off.
// Registered as "rd0".
namespace ramdisk {
bool init(uint32_t base, uint32_t bytes);
}
