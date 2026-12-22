#include "boot.h"
#include "../lib/string.h"

namespace {
BootInfo saved;
bool from_uefi = false;
}

namespace boot {

void init(uint32_t magic, uint32_t info_addr) {
    if (magic != BOOTINFO_MAGIC || !info_addr) return;
    const auto* in = reinterpret_cast<const BootInfo*>(info_addr);
    if (in->magic != BOOTINFO_MAGIC || in->version != BOOTINFO_VERSION) return;
    memcpy(&saved, in, sizeof(saved));
    from_uefi = true;
}

bool uefi() { return from_uefi; }
const BootInfo* info() { return from_uefi ? &saved : nullptr; }

} // namespace boot
