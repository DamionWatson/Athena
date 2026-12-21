#pragma once
#include <stdint.h>

// Key codes returned by the input layer: printable ASCII, plus these.
enum Key : int {
    KEY_NONE = 0,
    KEY_BACKSPACE = 8, KEY_TAB = 9, KEY_ENTER = 10, KEY_ESC = 27,
    KEY_UP = 0x100, KEY_DOWN, KEY_LEFT, KEY_RIGHT,
    KEY_HOME, KEY_END, KEY_PGUP, KEY_PGDN, KEY_DELETE, KEY_INSERT,
    KEY_F1, KEY_F2, KEY_F3, KEY_F4, KEY_F5, KEY_F6, KEY_F7, KEY_F8, KEY_F9, KEY_F10,
};

constexpr int KEY_CTRL(char c) { return c & 0x1F; }   // Ctrl+letter -> 1..26

// PS/2 keyboard (scancode set 1), interrupt driven (IRQ1) with a key queue.
namespace keyboard {
void init();
int poll();           // returns KEY_NONE if no key is waiting
void service();       // read a byte the controller is holding (after a BIOS call)
}

// Unified input: keyboard first, then serial (with ANSI escape decoding).
namespace input {
int poll();
int wait_key();
}
