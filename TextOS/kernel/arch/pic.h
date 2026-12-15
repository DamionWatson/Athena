#pragma once
#include <stdint.h>

// 8259A programmable interrupt controllers (master + slave).
namespace pic {
constexpr uint8_t IRQ_BASE = 32;   // IRQ0 -> vector 32
void init();                       // remap, mask everything
void unmask(int irq);
void mask(int irq);
void eoi(int irq);
bool is_spurious(int irq);         // IRQ7/IRQ15 spurious check
}
