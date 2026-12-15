#include "serial.h"
#include "../include/io.h"

namespace {
constexpr uint16_t COM1 = 0x3F8;
bool present = false;
}

namespace serial {

void init() {
    outb(COM1 + 1, 0x00);   // no interrupts
    outb(COM1 + 3, 0x80);   // DLAB on
    outb(COM1 + 0, 0x01);   // 115200 baud
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x03);   // 8N1
    outb(COM1 + 2, 0xC7);   // FIFO on, cleared
    outb(COM1 + 4, 0x1E);   // loopback test
    outb(COM1 + 0, 0xAE);
    if (inb(COM1 + 0) != 0xAE) { present = false; return; }
    outb(COM1 + 4, 0x0F);   // normal operation
    present = true;
}

void write_char(char c) {
    if (!present) return;
    for (int spin = 0; spin < 100000 && !(inb(COM1 + 5) & 0x20); ++spin) {}
    outb(COM1, static_cast<uint8_t>(c));
}

bool has_data() { return present && (inb(COM1 + 5) & 0x01); }

char read_char() { return static_cast<char>(inb(COM1)); }

} // namespace serial
