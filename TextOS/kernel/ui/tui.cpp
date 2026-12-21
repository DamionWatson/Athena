#include "tui.h"
#include "../drivers/vga.h"
#include "../drivers/serial.h"
#include "../lib/console.h"
#include "../lib/string.h"

namespace {
uint16_t back[tui::H][tui::W];
uint16_t front[tui::H][tui::W];
bool front_valid = false;
int cur_x = -1, cur_y = 0;

void sputs(const char* s) { while (*s) serial::write_char(*s++); }
void sgoto(int x, int y) {
    char b[16];
    ksnprintf(b, sizeof(b), "\x1b[%d;%dH", y + 1, x + 1);
    sputs(b);
}
// Serial terminals get plain ASCII: CP437 line-drawing characters become - | +.
char ascii(uint8_t c) {
    if (c >= 32 && c < 127) return static_cast<char>(c);
    switch (c) {
        case 0xB3: case 0xBA: return '|';
        case 0xC4: case 0xCD: return '-';
        case 0xDA: case 0xBF: case 0xC0: case 0xD9: case 0xC9: case 0xBB: case 0xC8: case 0xBC:
        case 0xC3: case 0xB4: case 0xC2: case 0xC1: case 0xC5: return '+';
        case 0x10: return '>';
        case 0x11: return '<';
        default: return '?';
    }
}
inline uint16_t cell(char c, uint8_t a) { return static_cast<uint16_t>(static_cast<uint8_t>(c) | (a << 8)); }
}

namespace tui {

void begin() {
    front_valid = false;
    cur_x = -1;
    clear(attr(vga::LIGHT_GREY, vga::BLACK));
    sputs("\x1b[0m\x1b[2J");
}

void end() {
    sputs("\x1b[0m\x1b[2J\x1b[H");
    vga::show_cursor(true);
    console::clear();
}

void clear(uint8_t a) {
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) back[y][x] = cell(' ', a);
}

void put(int x, int y, char c, uint8_t a) {
    if (x >= 0 && y >= 0 && x < W && y < H) back[y][x] = cell(c, a);
}

int text(int x, int y, const char* s, uint8_t a, int max_w) {
    int n = 0;
    for (; *s && x + n < W && (max_w < 0 || n < max_w); ++s, ++n) put(x + n, y, *s, a);
    return n;
}

void fill(int x, int y, int w, char c, uint8_t a) {
    for (int i = 0; i < w; ++i) put(x + i, y, c, a);
}

void cursor(int x, int y) { cur_x = x; cur_y = y; }

void flush() {
    for (int y = 0; y < H; ++y) {
        if (front_valid && !memcmp(back[y], front[y], sizeof(back[y]))) continue;
        for (int x = 0; x < W; ++x) {
            uint16_t v = back[y][x];
            if (!front_valid || v != front[y][x]) vga::put_at(x, y, static_cast<char>(v & 0xFF), static_cast<uint8_t>(v >> 8));
        }
        // Serial: rewrite the row (79 columns so the terminal never wraps/scrolls).
        sgoto(0, y);
        bool rev = false;
        for (int x = 0; x < W - 1; ++x) {
            uint16_t v = back[y][x];
            bool r = (v >> 12) != 0;              // any background colour -> reverse video
            if (r != rev) { sputs(r ? "\x1b[7m" : "\x1b[0m"); rev = r; }
            serial::write_char(ascii(static_cast<uint8_t>(v & 0xFF)));
        }
        if (rev) sputs("\x1b[0m");
        memcpy(front[y], back[y], sizeof(back[y]));
    }
    front_valid = true;
    if (cur_x >= 0) {
        vga::show_cursor(true);
        vga::set_cursor(cur_x, cur_y);
        sgoto(cur_x, cur_y);
    } else {
        vga::show_cursor(false);
    }
}

} // namespace tui
