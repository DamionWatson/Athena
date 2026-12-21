#pragma once
#include <stdint.h>
#include <stdarg.h>

// Scrolling text console on VGA, mirrored to the serial port.
namespace console {
void init();
void clear();
void putc(char c);
void write(const char* s);
void set_color(uint8_t fg, uint8_t bg);
uint8_t color();
int cursor_x();
int cursor_y();
void printf(const char* fmt, ...);
void vprintf(const char* fmt, va_list ap);

// Capture: while on, output goes into a memory buffer instead of the screen.
void capture_begin();
char* capture_end(uint32_t* len);   // stops; returns a new[] NUL-terminated buffer
void capture_pause(bool paused);    // e.g. to show a yes/no question
bool capturing();
}

// Format into a buffer (supports %s %c %d %u %x %X %p %% with width (or *), .precision (for %s) and '0'/'-' flags).
int ksnprintf(char* buf, int size, const char* fmt, ...);
int kvsnprintf(char* buf, int size, const char* fmt, va_list ap);
