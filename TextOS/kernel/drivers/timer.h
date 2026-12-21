#pragma once
#include <stdint.h>

// 8253/8254 PIT channel 0 on IRQ0, plus the PC speaker on channel 2.
namespace timer {
constexpr uint32_t HZ = 1000;     // one tick per millisecond
void init();
uint32_t ticks();                 // milliseconds since boot (wraps after ~49 days)
uint32_t seconds();
void add_ms(uint32_t ms);         // time spent with the timer stopped (BIOS calls)
void sleep_ms(uint32_t ms);       // halts the CPU between ticks
void beep(uint32_t freq_hz, uint32_t ms);
}
