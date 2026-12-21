#include "pager.h"
#include "../lib/console.h"
#include "../drivers/keyboard.h"
#include "../drivers/vga.h"

namespace {
constexpr int COLS = 80;
constexpr int PAGE = 24;          // rows per page; the 25th holds the prompt
const char PROMPT[] = "-- More -- (Space: next page, Enter: next line, q: quit)";

// Returns how many more rows may be printed: 0 = quit.
int ask(int done_pct) {
    uint8_t saved = console::color();
    console::set_color(vga::BLACK, vga::LIGHT_GREY);
    console::printf("%s %d%%", PROMPT, done_pct);
    console::set_color(saved & 0x0F, saved >> 4);
    int n = static_cast<int>(sizeof(PROMPT) - 1) + 2 + (done_pct >= 10 ? 2 : 1);
    int k;
    for (;;) {
        k = input::wait_key();
        if (k == ' ' || k == KEY_PGDN || k == 'f') { k = PAGE; break; }
        if (k == KEY_ENTER || k == KEY_DOWN || k == 'j') { k = 1; break; }
        if (k == 'q' || k == 'Q' || k == KEY_ESC || k == KEY_CTRL('c')) { k = 0; break; }
    }
    while (n--) console::putc('\b');
    return k;
}
}

namespace pager {

void show(const char* text, uint32_t len) {
    int room = PAGE;
    int col = 0;
    for (uint32_t i = 0; i < len; ++i) {
        char c = text[i];
        if (c == '\r') continue;
        if (room == 0) {
            room = ask(static_cast<int>((i / 16 * 100) / (len / 16 + 1)));
            if (!room) return;
        }
        if (c == '\t') { do { console::putc(' '); ++col; } while (col % 4); }
        else if (c == '\n') { console::putc('\n'); col = 0; --room; continue; }
        else { console::putc((c >= 32 && c < 127) ? c : '.'); ++col; }
        if (col >= COLS) { col = 0; --room; }       // the console wrapped the line
    }
    if (col) console::putc('\n');
}

} // namespace pager
