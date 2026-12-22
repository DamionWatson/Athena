#pragma once
#include <stdint.h>
#include "bootinfo.h"

// How the kernel was started: by the BIOS boot sector or by the UEFI loader.
namespace boot {
void init(uint32_t magic, uint32_t info_addr);   // first thing kmain does
bool uefi();
const BootInfo* info();                          // nullptr after a BIOS boot
}
