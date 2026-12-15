// 64-bit division helpers that GCC calls on 32-bit x86 (normally from libgcc,
// which a freestanding kernel does not link).
#include <stdint.h>

extern "C" {

uint64_t __udivmoddi4(uint64_t n, uint64_t d, uint64_t* rem) {
    if (d == 0) { volatile int z = 0; z = 1 / z; }      // trap like a hardware divide
    uint64_t q = 0, r = 0;
    for (int i = 63; i >= 0; --i) {
        r = (r << 1) | ((n >> i) & 1);
        if (r >= d) { r -= d; q |= (1ull << i); }
    }
    if (rem) *rem = r;
    return q;
}

uint64_t __udivdi3(uint64_t n, uint64_t d) { return __udivmoddi4(n, d, nullptr); }

uint64_t __umoddi3(uint64_t n, uint64_t d) { uint64_t r; __udivmoddi4(n, d, &r); return r; }

int64_t __divdi3(int64_t n, int64_t d) {
    bool neg = (n < 0) != (d < 0);
    uint64_t q = __udivdi3(n < 0 ? -static_cast<uint64_t>(n) : n, d < 0 ? -static_cast<uint64_t>(d) : d);
    return neg ? -static_cast<int64_t>(q) : static_cast<int64_t>(q);
}

int64_t __moddi3(int64_t n, int64_t d) {
    uint64_t r;
    __udivmoddi4(n < 0 ? -static_cast<uint64_t>(n) : n, d < 0 ? -static_cast<uint64_t>(d) : d, &r);
    return n < 0 ? -static_cast<int64_t>(r) : static_cast<int64_t>(r);
}

}

extern "C" int __popcountsi2(uint32_t v) {
    int n = 0;
    while (v) { v &= v - 1; ++n; }
    return n;
}
