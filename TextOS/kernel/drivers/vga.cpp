#include "vga.h"
#include "font.h"
#include "../include/io.h"

namespace {
volatile uint16_t* const BUF = reinterpret_cast<volatile uint16_t*>(0xB8000);
inline uint16_t cell(char c, uint8_t a) { return static_cast<uint16_t>(static_cast<uint8_t>(c) | (a << 8)); }

// ---- framebuffer backend ----
bool fb = false;
uint8_t* fb_base = nullptr;
uint32_t fb_w = 0, fb_h = 0, fb_pitch = 0;
int fb_scale = 1, fb_x0 = 0, fb_y0 = 0;
uint32_t palette[16];
uint16_t shadow[vga::HEIGHT][vga::WIDTH];     // what each cell shows
int cur_x = 0, cur_y = 0;
bool cur_on = true;

// The standard VGA text-mode colours.
const uint8_t rgb[16][3] = {
    {0x00, 0x00, 0x00}, {0x00, 0x00, 0xAA}, {0x00, 0xAA, 0x00}, {0x00, 0xAA, 0xAA},
    {0xAA, 0x00, 0x00}, {0xAA, 0x00, 0xAA}, {0xAA, 0x55, 0x00}, {0xAA, 0xAA, 0xAA},
    {0x55, 0x55, 0x55}, {0x55, 0x55, 0xFF}, {0x55, 0xFF, 0x55}, {0x55, 0xFF, 0xFF},
    {0xFF, 0x55, 0x55}, {0xFF, 0x55, 0xFF}, {0xFF, 0xFF, 0x55}, {0xFF, 0xFF, 0xFF},
};

void draw_cell(int x, int y) {
    uint16_t v = shadow[y][x];
    const uint8_t* g = &font::glyphs[(v & 0xFF) * font::HEIGHT];
    uint32_t fg = palette[(v >> 8) & 0x0F], bg = palette[(v >> 12) & 0x0F];
    bool cursor = cur_on && x == cur_x && y == cur_y;
    int s = fb_scale;
    uint32_t px0 = static_cast<uint32_t>(fb_x0 + x * font::WIDTH * s);
    uint32_t py0 = static_cast<uint32_t>(fb_y0 + y * font::HEIGHT * s);
    for (int r = 0; r < font::HEIGHT; ++r) {
        uint8_t bits = (cursor && r >= 13 && r <= 14) ? 0xFF : g[r];
        for (int sy = 0; sy < s; ++sy) {
            auto* line = reinterpret_cast<volatile uint32_t*>(fb_base + (py0 + r * s + sy) * fb_pitch) + px0;
            for (int c = 0; c < font::WIDTH; ++c) {
                uint32_t col = (bits & (0x80 >> c)) ? fg : bg;
                for (int sx = 0; sx < s; ++sx) *line++ = col;
            }
        }
    }
}

void fb_set(int x, int y, uint16_t v) {
    if (shadow[y][x] == v) return;
    shadow[y][x] = v;
    draw_cell(x, y);
}
}

namespace vga {

void use_framebuffer(uint32_t base, uint32_t width, uint32_t height, uint32_t pitch, uint32_t format) {
    fb_base = reinterpret_cast<uint8_t*>(base);
    fb_w = width; fb_h = height; fb_pitch = pitch;
    int sx = static_cast<int>(width / (WIDTH * font::WIDTH));
    int sy = static_cast<int>(height / (HEIGHT * font::HEIGHT));
    fb_scale = sx < sy ? sx : sy;
    if (fb_scale < 1) fb_scale = 1;
    // Centre the 80x25 text area; if the screen is too small, show its top-left part.
    int tw = WIDTH * font::WIDTH * fb_scale, th = HEIGHT * font::HEIGHT * fb_scale;
    fb_x0 = static_cast<int>(width) > tw ? (static_cast<int>(width) - tw) / 2 : 0;
    fb_y0 = static_cast<int>(height) > th ? (static_cast<int>(height) - th) / 2 : 0;
    for (int i = 0; i < 16; ++i) {
        uint32_t r = rgb[i][0], g = rgb[i][1], b = rgb[i][2];
        palette[i] = format == 1 ? (b << 16) | (g << 8) | r : (r << 16) | (g << 8) | b;
    }
    for (uint32_t y = 0; y < height; ++y) {             // black background, borders too
        auto* line = reinterpret_cast<volatile uint32_t*>(fb_base + y * pitch);
        for (uint32_t x = 0; x < width; ++x) line[x] = 0;
    }
    for (int y = 0; y < HEIGHT; ++y)
        for (int x = 0; x < WIDTH; ++x) shadow[y][x] = cell(' ', attr(LIGHT_GREY, BLACK));
    fb = true;
}

bool framebuffer() { return fb; }
int scale() { return fb_scale; }

void init() { show_cursor(true); }

void clear(uint8_t a) {
    if (fb) {
        for (int y = 0; y < HEIGHT; ++y)
            for (int x = 0; x < WIDTH; ++x) fb_set(x, y, cell(' ', a));
        return;
    }
    for (int i = 0; i < WIDTH * HEIGHT; ++i) BUF[i] = cell(' ', a);
}

void put_at(int x, int y, char c, uint8_t a) {
    if (x < 0 || y < 0 || x >= WIDTH || y >= HEIGHT) return;
    if (fb) { fb_set(x, y, cell(c, a)); return; }
    BUF[y * WIDTH + x] = cell(c, a);
}

void scroll_up(uint8_t a) {
    if (fb) {   // redraw only the cells whose contents change
        for (int y = 0; y < HEIGHT; ++y)
            for (int x = 0; x < WIDTH; ++x)
                fb_set(x, y, y < HEIGHT - 1 ? shadow[y + 1][x] : cell(' ', a));
        return;
    }
    for (int i = 0; i < WIDTH * (HEIGHT - 1); ++i) BUF[i] = BUF[i + WIDTH];
    for (int x = 0; x < WIDTH; ++x) BUF[(HEIGHT - 1) * WIDTH + x] = cell(' ', a);
}

void set_cursor(int x, int y) {
    if (fb) {
        if (x == cur_x && y == cur_y) return;
        int ox = cur_x, oy = cur_y;
        cur_x = x; cur_y = y;
        if (ox >= 0 && ox < WIDTH && oy >= 0 && oy < HEIGHT) draw_cell(ox, oy);
        if (x >= 0 && x < WIDTH && y >= 0 && y < HEIGHT) draw_cell(x, y);
        return;
    }
    uint16_t pos = static_cast<uint16_t>(y * WIDTH + x);
    outb(0x3D4, 0x0F); outb(0x3D5, pos & 0xFF);
    outb(0x3D4, 0x0E); outb(0x3D5, (pos >> 8) & 0xFF);
}

void show_cursor(bool on) {
    if (fb) {
        if (on == cur_on) return;
        cur_on = on;
        if (cur_x >= 0 && cur_x < WIDTH && cur_y >= 0 && cur_y < HEIGHT) draw_cell(cur_x, cur_y);
        return;
    }
    if (on) {
        outb(0x3D4, 0x0A); outb(0x3D5, (inb(0x3D5) & 0xC0) | 13);
        outb(0x3D4, 0x0B); outb(0x3D5, (inb(0x3D5) & 0xE0) | 15);
    } else {
        outb(0x3D4, 0x0A); outb(0x3D5, 0x20);
    }
}

} // namespace vga
