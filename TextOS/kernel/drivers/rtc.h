#pragma once
#include <stdint.h>

// CMOS real-time clock.
namespace rtc {
struct DateTime { uint16_t year; uint8_t month, day, hour, minute, second; };
DateTime now();
}
