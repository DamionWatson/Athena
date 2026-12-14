#include "vga.h"
#include "../include/io.h"

namespace {
volatile uint16_t* const BUF = reinterpret_cast<volatile uint16_t*>(0xB8000);
inline uint16_t cell(char c, uint8_t a) { return static_cast<uint16_t>(static_cast<uint8_t>(c) | (a << 8)); }
}

namespace vga {

void init() { show_cursor(true); }

void clear(uint8_t a) {
    for (int i = 0; i < WIDTH * HEIGHT; ++i) BUF[i] = cell(' ', a);
}

void put_at(int x, int y, char c, uint8_t a) {
    if (x < 0 || y < 0 || x >= WIDTH || y >= HEIGHT) return;
    BUF[y * WIDTH + x] = cell(c, a);
}

void scroll_up(uint8_t a) {
    for (int i = 0; i < WIDTH * (HEIGHT - 1); ++i) BUF[i] = BUF[i + WIDTH];
    for (int x = 0; x < WIDTH; ++x) BUF[(HEIGHT - 1) * WIDTH + x] = cell(' ', a);
}

void set_cursor(int x, int y) {
    uint16_t pos = static_cast<uint16_t>(y * WIDTH + x);
    outb(0x3D4, 0x0F); outb(0x3D5, pos & 0xFF);
    outb(0x3D4, 0x0E); outb(0x3D5, (pos >> 8) & 0xFF);
}

void show_cursor(bool on) {
    if (on) {
        outb(0x3D4, 0x0A); outb(0x3D5, (inb(0x3D5) & 0xC0) | 13);
        outb(0x3D4, 0x0B); outb(0x3D5, (inb(0x3D5) & 0xE0) | 15);
    } else {
        outb(0x3D4, 0x0A); outb(0x3D5, 0x20);
    }
}

} // namespace vga
