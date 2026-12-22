#pragma once
#include <stdint.h>

// The 80x25 text screen. After a BIOS boot this is VGA text mode at 0xB8000.
// After a UEFI boot there is no text mode, so the same 80x25 cells are drawn on
// the graphics framebuffer with a built-in 8x16 font (scaled up on big screens).
namespace vga {
constexpr int WIDTH = 80;
constexpr int HEIGHT = 25;

enum Color : uint8_t {
    BLACK, BLUE, GREEN, CYAN, RED, MAGENTA, BROWN, LIGHT_GREY,
    DARK_GREY, LIGHT_BLUE, LIGHT_GREEN, LIGHT_CYAN, LIGHT_RED, LIGHT_MAGENTA, YELLOW, WHITE
};

constexpr uint8_t attr(uint8_t fg, uint8_t bg) { return static_cast<uint8_t>(fg | (bg << 4)); }

// Switch to drawing on a framebuffer (32 bits per pixel). format: 0 = BGRx, 1 = RGBx.
void use_framebuffer(uint32_t base, uint32_t width, uint32_t height, uint32_t pitch, uint32_t format);
bool framebuffer();               // true when drawing on a framebuffer
int scale();                      // framebuffer: pixels per font pixel

void init();
void clear(uint8_t attribute);
void put_at(int x, int y, char c, uint8_t attribute);
void scroll_up(uint8_t attribute);
void set_cursor(int x, int y);
void show_cursor(bool on);
}
