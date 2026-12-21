#include "timer.h"
#include "../arch/interrupts.h"
#include "../include/io.h"

namespace {
constexpr uint32_t PIT_BASE_HZ = 1193182;
volatile uint32_t tick_count = 0;

void on_tick(InterruptFrame*) { tick_count = tick_count + 1; }

void pit_channel(uint8_t channel, uint8_t mode, uint32_t freq) {
    uint32_t divisor = PIT_BASE_HZ / freq;
    if (divisor > 0xFFFF) divisor = 0xFFFF;
    if (divisor < 1) divisor = 1;
    outb(0x43, static_cast<uint8_t>((channel << 6) | 0x30 | (mode << 1)));   // lobyte/hibyte
    outb(0x40 + channel, divisor & 0xFF);
    outb(0x40 + channel, (divisor >> 8) & 0xFF);
}
}

namespace timer {

void init() {
    pit_channel(0, 3, HZ);                    // square wave generator
    interrupts::set_irq_handler(0, on_tick);
}

uint32_t ticks() { return tick_count; }
void add_ms(uint32_t ms) { tick_count = tick_count + ms; }
uint32_t seconds() { return tick_count / HZ; }

void sleep_ms(uint32_t ms) {
    uint32_t start = tick_count;
    while (tick_count - start < ms) cpu_halt();
}

void beep(uint32_t freq_hz, uint32_t ms) {
    if (freq_hz < 20) freq_hz = 20;
    pit_channel(2, 3, freq_hz);
    outb(0x61, inb(0x61) | 0x03);             // gate speaker on
    sleep_ms(ms);
    outb(0x61, inb(0x61) & ~0x03);
}

} // namespace timer
