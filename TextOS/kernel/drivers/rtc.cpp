#include "rtc.h"
#include "../include/io.h"

namespace {
uint8_t cmos(uint8_t reg) { outb(0x70, reg); return inb(0x71); }
uint8_t bcd(uint8_t v) { return static_cast<uint8_t>((v & 0x0F) + (v >> 4) * 10); }

rtc::DateTime read_raw() {
    while (cmos(0x0A) & 0x80) {}   // wait while an update is in progress
    return {cmos(0x09), cmos(0x08), cmos(0x07), cmos(0x04), cmos(0x02), cmos(0x00)};
}
}

namespace rtc {

DateTime now() {
    DateTime a = read_raw(), b;
    do { b = a; a = read_raw(); }   // read twice until stable
    while (a.second != b.second || a.minute != b.minute);
    uint8_t status_b = cmos(0x0B);
    if (!(status_b & 0x04)) {       // BCD mode
        a.second = bcd(a.second); a.minute = bcd(a.minute);
        a.hour = static_cast<uint8_t>(bcd(a.hour & 0x7F) | (a.hour & 0x80));
        a.day = bcd(a.day); a.month = bcd(a.month); a.year = bcd(static_cast<uint8_t>(a.year));
    }
    if (!(status_b & 0x02) && (a.hour & 0x80))   // 12-hour mode, PM
        a.hour = static_cast<uint8_t>(((a.hour & 0x7F) + 12) % 24);
    a.year = static_cast<uint16_t>(a.year + 2000);
    return a;
}

} // namespace rtc
