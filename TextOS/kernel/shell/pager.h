#pragma once
#include <stdint.h>

// Line-based pager used by `more`, `cmd | more` and `help <command>`: prints a
// screenful, then waits at a "-- More --" prompt. Works on the screen and over
// the serial port (unlike the full-screen `view`).
namespace pager {
void show(const char* text, uint32_t len);
}
