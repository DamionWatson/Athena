#include "keyboard.h"
#include "serial.h"
#include "../include/io.h"
#include "../arch/interrupts.h"
#include "timer.h"

namespace {

bool shift = false, ctrl = false, caps = false, extended = false;

const char normal_map[128] = {
    0, 27, '1','2','3','4','5','6','7','8','9','0','-','=', 8, 9,
    'q','w','e','r','t','y','u','i','o','p','[',']', 10, 0, 'a','s',
    'd','f','g','h','j','k','l',';','\'','`', 0, '\\','z','x','c','v',
    'b','n','m',',','.','/', 0, '*', 0, ' ',
};
const char shift_map[128] = {
    0, 27, '!','@','#','$','%','^','&','*','(',')','_','+', 8, 9,
    'Q','W','E','R','T','Y','U','I','O','P','{','}', 10, 0, 'A','S',
    'D','F','G','H','J','K','L',':','"','~', 0, '|','Z','X','C','V',
    'B','N','M','<','>','?', 0, '*', 0, ' ',
};

int translate(uint8_t sc) {
    bool release = sc & 0x80;
    uint8_t code = sc & 0x7F;

    if (extended) {
        extended = false;
        if (code == 0x1D) { ctrl = !release; return KEY_NONE; }   // right ctrl
        if (release) return KEY_NONE;
        switch (code) {
            case 0x48: return KEY_UP;     case 0x50: return KEY_DOWN;
            case 0x4B: return KEY_LEFT;   case 0x4D: return KEY_RIGHT;
            case 0x47: return KEY_HOME;   case 0x4F: return KEY_END;
            case 0x49: return KEY_PGUP;   case 0x51: return KEY_PGDN;
            case 0x53: return KEY_DELETE; case 0x52: return KEY_INSERT;
            case 0x1C: return KEY_ENTER;  case 0x35: return '/';
            default: return KEY_NONE;
        }
    }

    switch (code) {
        case 0x2A: case 0x36: shift = !release; return KEY_NONE;
        case 0x1D: ctrl = !release; return KEY_NONE;
        case 0x3A: if (!release) caps = !caps; return KEY_NONE;
    }
    if (release) return KEY_NONE;
    if (code >= 0x3B && code <= 0x44) return KEY_F1 + (code - 0x3B);

    char c = shift ? shift_map[code] : normal_map[code];
    if (!c) return KEY_NONE;
    if (caps && c >= 'a' && c <= 'z' && !shift) c -= 32;
    else if (caps && c >= 'A' && c <= 'Z' && shift) c += 32;
    if (ctrl && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) return KEY_CTRL(c);
    return c;
}

// Serial input arrives as a byte stream; decode VT100/xterm escapes for arrows,
// Home/End, PgUp/PgDn, Insert/Delete and F1-F10. A lone Esc is reported once no
// further byte follows it within ESC_WAIT_MS (see input::poll).
constexpr uint32_t ESC_WAIT_MS = 40;
int esc_state = 0;            // 0 none, 1 got ESC, 2 got ESC [ (CSI), 3 got ESC O (SS3)
int esc_param = 0;
uint32_t esc_time = 0;

int csi_tilde(int n) {
    switch (n) {
        case 1: case 7: return KEY_HOME;   case 4: case 8: return KEY_END;
        case 2: return KEY_INSERT;         case 3: return KEY_DELETE;
        case 5: return KEY_PGUP;           case 6: return KEY_PGDN;
        case 11: return KEY_F1; case 12: return KEY_F2; case 13: return KEY_F3; case 14: return KEY_F4;
        case 15: return KEY_F5; case 17: return KEY_F6; case 18: return KEY_F7; case 19: return KEY_F8;
        case 20: return KEY_F9; case 21: return KEY_F10;
        default: return KEY_NONE;
    }
}

int csi_final(char c) {
    switch (c) {
        case 'A': return KEY_UP;    case 'B': return KEY_DOWN;
        case 'C': return KEY_RIGHT; case 'D': return KEY_LEFT;
        case 'H': return KEY_HOME;  case 'F': return KEY_END;
        case 'P': return KEY_F1;    case 'Q': return KEY_F2;
        case 'R': return KEY_F3;    case 'S': return KEY_F4;
        default: return KEY_NONE;
    }
}

int serial_translate(char ch) {
    uint8_t c = static_cast<uint8_t>(ch);
    if (esc_state == 1) {
        if (c == '[') { esc_state = 2; esc_param = 0; return KEY_NONE; }
        if (c == 'O') { esc_state = 3; return KEY_NONE; }
        esc_state = 0;
        if (c == 27) { esc_state = 1; esc_time = timer::ticks(); }
        return KEY_ESC;           // Esc followed by an ordinary key: the key is dropped
    }
    if (esc_state == 2) {
        if (c >= '0' && c <= '9') { esc_param = esc_param * 10 + (c - '0'); return KEY_NONE; }
        if (c == ';') return KEY_NONE;                       // modifiers are ignored
        esc_state = 0;
        return c == '~' ? csi_tilde(esc_param) : csi_final(static_cast<char>(c));
    }
    if (esc_state == 3) { esc_state = 0; return csi_final(static_cast<char>(c)); }
    if (c == 27) { esc_state = 1; esc_time = timer::ticks(); return KEY_NONE; }
    if (c == '\r' || c == '\n') return KEY_ENTER;
    if (c == 0x7F || c == 0x08) return KEY_BACKSPACE;
    return c;
}

// Key presses are decoded in the IRQ1 handler and queued in a ring buffer.
constexpr int QUEUE_SIZE = 128;
volatile int queue[QUEUE_SIZE];
volatile uint32_t q_head = 0, q_tail = 0;   // head: next write, tail: next read

void on_irq(InterruptFrame*) {
    uint8_t status = inb(0x64);
    if (!(status & 0x01)) return;
    uint8_t sc = inb(0x60);
    if (status & 0x20) return;                // mouse byte
    if (sc == 0xE0) { extended = true; return; }
    int k = translate(sc);
    if (k == KEY_NONE) return;
    if (q_head - q_tail < QUEUE_SIZE) {       // drop keys when full
        queue[q_head % QUEUE_SIZE] = k;
        q_head = q_head + 1;
    }
}

} // namespace

namespace keyboard {

void init() {
    while (inb(0x64) & 0x01) inb(0x60);   // flush pending bytes
    interrupts::set_irq_handler(1, on_irq);
}

void service() { on_irq(nullptr); }

int poll() {
    if (q_tail == q_head) return KEY_NONE;
    int k = queue[q_tail % QUEUE_SIZE];
    q_tail = q_tail + 1;
    return k;
}

} // namespace keyboard

namespace input {

int poll() {
    int k = keyboard::poll();
    if (k != KEY_NONE) return k;
    while (serial::has_data()) {
        k = serial_translate(serial::read_char());
        if (k != KEY_NONE) return k;
    }
    if (esc_state == 1 && timer::ticks() - esc_time >= ESC_WAIT_MS) { esc_state = 0; return KEY_ESC; }
    return KEY_NONE;
}

int wait_key() {
    for (;;) {
        int k = poll();
        if (k != KEY_NONE) return k;
        cpu_halt();                       // sleep until the next interrupt (key or timer tick)
    }
}

} // namespace input
