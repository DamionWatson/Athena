#pragma once
#include <stdint.h>

// Built-in 8x16 font used to draw text on a graphics framebuffer (UEFI boot).
namespace font {
constexpr int WIDTH = 8, HEIGHT = 16;
extern const uint8_t glyphs[256 * 16];
}
