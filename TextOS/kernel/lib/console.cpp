#include "console.h"
#include "../drivers/vga.h"
#include "../drivers/serial.h"
#include "string.h"

namespace {
int cx = 0, cy = 0;

// Output capture for `command | more` and `command > file`.
constexpr uint32_t CAPTURE_MAX = 4 * 1024 * 1024;
char* cap_buf = nullptr;
uint32_t cap_len = 0, cap_size = 0;
bool cap_on = false, cap_paused = false;

void capture_char(char c) {
    if (c == '\b') { if (cap_len) --cap_len; return; }
    if (cap_len + 1 >= cap_size) {
        if (cap_size >= CAPTURE_MAX) return;              // drop the rest
        uint32_t n = cap_size ? cap_size * 2 : 4096;
        char* b = new char[n];
        if (!b) return;
        if (cap_buf) { memcpy(b, cap_buf, cap_len); delete[] cap_buf; }
        cap_buf = b;
        cap_size = n;
    }
    cap_buf[cap_len++] = c;
}
uint8_t cur_attr = vga::attr(vga::LIGHT_GREY, vga::BLACK);

void newline() {
    cx = 0;
    if (++cy >= vga::HEIGHT) { vga::scroll_up(cur_attr); cy = vga::HEIGHT - 1; }
}

// Output sink used by the formatter: either a buffer or the console.
struct Sink {
    char* buf; int size; int len;
    void put(char c) {
        if (buf) { if (len + 1 < size) buf[len] = c; }
        else console::putc(c);
        ++len;
    }
};

void fmt_uint(Sink& s, uint32_t v, unsigned base, bool upper, int width, char pad, bool left) {
    char tmp[16]; int n = 0;
    const char* digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    do { tmp[n++] = digits[v % base]; v /= base; } while (v);
    if (!left) for (int i = n; i < width; ++i) s.put(pad);
    while (n) s.put(tmp[--n]);
}

void format(Sink& s, const char* fmt, va_list ap) {
    for (; *fmt; ++fmt) {
        if (*fmt != '%') { s.put(*fmt); continue; }
        ++fmt;
        bool left = false; char pad = ' '; int width = 0;
        if (*fmt == '-') { left = true; ++fmt; }
        if (*fmt == '0') { pad = '0'; ++fmt; }
        if (*fmt == '*') { width = va_arg(ap, int); ++fmt; if (width < 0) { left = true; width = -width; } }
        while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (*fmt++ - '0');
        int precision = -1;
        if (*fmt == '.') {
            ++fmt; precision = 0;
            if (*fmt == '*') { precision = va_arg(ap, int); ++fmt; if (precision < 0) precision = -1; }
            while (*fmt >= '0' && *fmt <= '9') precision = precision * 10 + (*fmt++ - '0');
        }
        int start = s.len;
        switch (*fmt) {
            case 's': {
                const char* str = va_arg(ap, const char*);
                if (!str) str = "(null)";
                int n = 0; while (str[n] && (precision < 0 || n < precision)) ++n;
                if (!left) for (int i = n; i < width; ++i) s.put(' ');
                for (int i = 0; i < n; ++i) s.put(str[i]);
                break;
            }
            case 'c': s.put(static_cast<char>(va_arg(ap, int))); break;
            case 'd': {
                int v = va_arg(ap, int);
                uint32_t u = static_cast<uint32_t>(v);
                if (v < 0) { s.put('-'); u = 0u - u; if (width) --width; }
                fmt_uint(s, u, 10, false, width, pad, left);
                break;
            }
            case 'u': fmt_uint(s, va_arg(ap, uint32_t), 10, false, width, pad, left); break;
            case 'x': fmt_uint(s, va_arg(ap, uint32_t), 16, false, width, pad, left); break;
            case 'X': fmt_uint(s, va_arg(ap, uint32_t), 16, true, width, pad, left); break;
            case 'p': s.put('0'); s.put('x'); fmt_uint(s, va_arg(ap, uint32_t), 16, false, 8, '0', false); break;
            case '%': s.put('%'); break;
            case 0: return;
            default: s.put('%'); s.put(*fmt); break;
        }
        if (left) while (s.len - start < width) s.put(' ');
    }
}
} // namespace

namespace console {

void init() { vga::init(); clear(); }

void capture_begin() {
    cap_len = 0;
    cap_on = true;
    cap_paused = false;
}

char* capture_end(uint32_t* len) {
    cap_on = false;
    char* out = new char[cap_len + 1];
    if (out) {
        if (cap_len) memcpy(out, cap_buf, cap_len);
        out[cap_len] = 0;
    }
    *len = out ? cap_len : 0;
    delete[] cap_buf;
    cap_buf = nullptr;
    cap_len = cap_size = 0;
    return out;
}

void capture_pause(bool paused) { cap_paused = paused; }
bool capturing() { return cap_on && !cap_paused; }

void clear() {
    if (capturing()) return;
    vga::clear(cur_attr);
    cx = cy = 0;
    vga::set_cursor(0, 0);
    serial::write_char('\r'); serial::write_char('\n');
}

void putc(char c) {
    if (capturing()) { capture_char(c); return; }
    if (c == '\n') {
        serial::write_char('\r'); serial::write_char('\n');
        newline();
    } else if (c == '\r') {
        cx = 0;
    } else if (c == '\b') {
        serial::write_char('\b'); serial::write_char(' '); serial::write_char('\b');
        if (cx > 0) --cx;
        else if (cy > 0) { --cy; cx = vga::WIDTH - 1; }
        vga::put_at(cx, cy, ' ', cur_attr);
    } else if (c == '\t') {
        do { putc(' '); } while (cx % 4);
        return;
    } else {
        serial::write_char(c);
        vga::put_at(cx, cy, c, cur_attr);
        if (++cx >= vga::WIDTH) newline();
    }
    vga::set_cursor(cx, cy);
}

void write(const char* s) { while (*s) putc(*s++); }

void set_color(uint8_t fg, uint8_t bg) { cur_attr = vga::attr(fg, bg); }
uint8_t color() { return cur_attr; }
int cursor_x() { return cx; }
int cursor_y() { return cy; }

void vprintf(const char* fmt, va_list ap) {
    Sink s{nullptr, 0, 0};
    format(s, fmt, ap);
}

void printf(const char* fmt, ...) {
    va_list ap; va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
}

} // namespace console

int kvsnprintf(char* buf, int size, const char* fmt, va_list ap) {
    Sink s{buf, size, 0};
    format(s, fmt, ap);
    if (size > 0) buf[s.len < size ? s.len : size - 1] = 0;
    return s.len;
}

int ksnprintf(char* buf, int size, const char* fmt, ...) {
    va_list ap; va_start(ap, fmt);
    int n = kvsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return n;
}
