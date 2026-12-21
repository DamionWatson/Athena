#pragma once
#include <stdint.h>

// Calls into the PC BIOS from protected mode by briefly dropping back to real
// mode (see boot/bios16.asm). Used for disks the kernel has no driver for, such
// as the USB stick the PC booted from. Interrupts and timer ticks are paused
// while the BIOS runs; the time it took is added to the kernel clock afterwards.
namespace bios {

struct Regs {
    uint32_t eax, ebx, ecx, edx, esi, edi, ebp;
    uint16_t ds, es;
    uint32_t eflags;
    bool carry() const { return eflags & 1; }
};

// Low-memory areas the BIOS can reach (real-mode addresses below 64 KiB).
constexpr uint32_t DAP_ADDR = 0x0F00;          // 16-byte disk address packet / small structs
constexpr uint32_t BUFFER = 0x1000;            // transfer buffer
constexpr uint32_t BUFFER_SIZE = 0x4000;       // 16 KiB = 32 sectors

// A pointer to a fixed low-memory address. (Hidden from the optimiser, which
// otherwise treats addresses below 4 KiB as "null plus offset" and warns.)
template <class T> inline T* low(uint32_t addr) {
    asm("" : "+r"(addr));
    return reinterpret_cast<T*>(addr);
}

// Must run before the PIC is remapped: it records the BIOS's IRQ masks.
void init();
// Runs software interrupt `n` in real mode with the given registers; updates them.
void call(uint8_t n, Regs& r);

} // namespace bios
