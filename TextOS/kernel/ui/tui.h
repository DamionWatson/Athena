#pragma once
#include <stdint.h>

// Full-screen text UI layer for programs like the editor and file explorer.
// Programs draw into an 80x25 back buffer; flush() copies changed cells to the
// VGA screen and redraws changed rows on the serial port with ANSI escapes, so
// full-screen programs also work from a serial terminal (`make run-serial`).
namespace tui {
constexpr int W = 80;
constexpr int H = 25;

constexpr uint8_t attr(int fg, int bg) { return static_cast<uint8_t>(fg | (bg << 4)); }

void begin();                     // take over the screen
void end();                       // give it back to the console (clears it)
void clear(uint8_t a);
void put(int x, int y, char c, uint8_t a);
// Draws text clipped to `max_w` columns (-1: to the screen edge). Returns columns used.
int text(int x, int y, const char* s, uint8_t a, int max_w = -1);
void fill(int x, int y, int w, char c, uint8_t a);
void cursor(int x, int y);        // x < 0 hides the cursor
void flush();
}
