#pragma once
#include <stdint.h>

// COM1 UART (16550). Used as a debug mirror of the console and as a second
// input source, which lets tools/test_os.py drive the shell automatically.
namespace serial {
void init();
void write_char(char c);
bool has_data();
char read_char();
}
