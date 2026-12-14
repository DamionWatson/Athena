#pragma once
#include <stdint.h>

// Register state pushed by kernel/arch/isr_stubs.asm, lowest address first.
struct InterruptFrame {
    uint32_t gs, fs, es, ds;
    uint32_t edi, esi, ebp, esp_dummy, ebx, edx, ecx, eax;
    uint32_t vector, error_code;
    uint32_t eip, cs, eflags;
};

using IrqHandler = void (*)(InterruptFrame*);

namespace interrupts {
void init();                                  // GDT, IDT, PIC; interrupts stay off
void set_irq_handler(int irq, IrqHandler h);  // irq 0..15
inline void enable() { asm volatile("sti"); }
inline void disable() { asm volatile("cli"); }

// Save/restore the interrupt flag around a critical section.
inline uint32_t save_disable() {
    uint32_t flags;
    asm volatile("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
    return flags;
}
inline void restore(uint32_t flags) { if (flags & 0x200) asm volatile("sti" ::: "memory"); }
}
