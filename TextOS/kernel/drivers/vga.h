#pragma once
#include <stdint.h>

// 80x25 VGA text mode at 0xB8000.
namespace vga {
constexpr int WIDTH = 80;
constexpr int HEIGHT = 25;

enum Color : uint8_t {
    BLACK, BLUE, GREEN, CYAN, RED, MAGENTA, BROWN, LIGHT_GREY,
    DARK_GREY, LIGHT_BLUE, LIGHT_GREEN, LIGHT_CYAN, LIGHT_RED, LIGHT_MAGENTA, YELLOW, WHITE
};

constexpr uint8_t attr(uint8_t fg, uint8_t bg) { return static_cast<uint8_t>(fg | (bg << 4)); }

void init();
void clear(uint8_t attribute);
void put_at(int x, int y, char c, uint8_t attribute);
void scroll_up(uint8_t attribute);
void set_cursor(int x, int y);
void show_cursor(bool on);
}
