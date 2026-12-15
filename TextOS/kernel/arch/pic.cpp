#include "pic.h"
#include "../include/io.h"

namespace {
constexpr uint16_t PIC1_CMD = 0x20, PIC1_DATA = 0x21;
constexpr uint16_t PIC2_CMD = 0xA0, PIC2_DATA = 0xA1;
}

namespace pic {

void init() {
    outb(PIC1_CMD, 0x11); io_wait();          // ICW1: init, expect ICW4
    outb(PIC2_CMD, 0x11); io_wait();
    outb(PIC1_DATA, IRQ_BASE); io_wait();     // ICW2: vector offsets
    outb(PIC2_DATA, IRQ_BASE + 8); io_wait();
    outb(PIC1_DATA, 0x04); io_wait();         // ICW3: slave on IRQ2
    outb(PIC2_DATA, 0x02); io_wait();
    outb(PIC1_DATA, 0x01); io_wait();         // ICW4: 8086 mode
    outb(PIC2_DATA, 0x01); io_wait();
    outb(PIC1_DATA, 0xFB);                    // mask all but the cascade line
    outb(PIC2_DATA, 0xFF);
}

void unmask(int irq) {
    uint16_t port = irq < 8 ? PIC1_DATA : PIC2_DATA;
    outb(port, inb(port) & ~(1 << (irq & 7)));
}

void mask(int irq) {
    uint16_t port = irq < 8 ? PIC1_DATA : PIC2_DATA;
    outb(port, inb(port) | (1 << (irq & 7)));
}

void eoi(int irq) {
    if (irq >= 8) outb(PIC2_CMD, 0x20);
    outb(PIC1_CMD, 0x20);
}

bool is_spurious(int irq) {
    if (irq != 7 && irq != 15) return false;
    uint16_t cmd = irq == 7 ? PIC1_CMD : PIC2_CMD;
    outb(cmd, 0x0B);                          // read in-service register
    if (inb(cmd) & 0x80) return false;
    if (irq == 15) outb(PIC1_CMD, 0x20);      // master still saw the cascade IRQ
    return true;
}

} // namespace pic
