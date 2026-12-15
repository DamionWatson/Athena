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
}

// Format into a buffer (supports %s %c %d %u %x %X %p %% with width, .precision (for %s) and '0'/'-' flags).
int ksnprintf(char* buf, int size, const char* fmt, ...);
int kvsnprintf(char* buf, int size, const char* fmt, va_list ap);
