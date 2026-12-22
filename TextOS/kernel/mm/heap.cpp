#include "heap.h"
#include "../boot/boot.h"
#include "../include/io.h"

namespace {

struct Block {
    size_t size;      // payload size in bytes
    bool free;
    Block* next;
    Block* prev;
};

Block* head = nullptr;
size_t heap_total = 0;

constexpr size_t ALIGN = 16;
inline size_t round_up(size_t n) { return (n + ALIGN - 1) & ~(ALIGN - 1); }
constexpr size_t HDR = (sizeof(Block) + ALIGN - 1) & ~(ALIGN - 1);

inline uint8_t* payload(Block* b) { return reinterpret_cast<uint8_t*>(b) + HDR; }

void merge_with_next(Block* b) {
    Block* n = b->next;
    if (!n || !n->free || payload(b) + b->size != reinterpret_cast<uint8_t*>(n)) return;
    b->size += HDR + n->size;
    b->next = n->next;
    if (b->next) b->next->prev = b;
}

} // namespace

namespace heap {

void init(uintptr_t start, size_t size) {
    start = (start + ALIGN - 1) & ~(ALIGN - 1);
    head = reinterpret_cast<Block*>(start);
    head->size = size - HDR;
    head->free = true;
    head->next = head->prev = nullptr;
    heap_total = size;
}

void* alloc(size_t size) {
    if (!size) size = 1;
    size = round_up(size);
    for (Block* b = head; b; b = b->next) {
        if (!b->free || b->size < size) continue;
        if (b->size >= size + HDR + ALIGN) {          // split
            auto* rest = reinterpret_cast<Block*>(payload(b) + size);
            rest->size = b->size - size - HDR;
            rest->free = true;
            rest->next = b->next;
            rest->prev = b;
            if (b->next) b->next->prev = rest;
            b->next = rest;
            b->size = size;
        }
        b->free = false;
        return payload(b);
    }
    return nullptr;
}

void free(void* p) {
    if (!p) return;
    auto* b = reinterpret_cast<Block*>(static_cast<uint8_t*>(p) - HDR);
    b->free = true;
    merge_with_next(b);
    if (b->prev && b->prev->free) merge_with_next(b->prev);
}

size_t total() { return heap_total; }

size_t used() {
    size_t u = 0;
    for (Block* b = head; b; b = b->next) u += HDR + (b->free ? 0 : b->size);
    return u;
}

size_t free_blocks() {
    size_t n = 0;
    for (Block* b = head; b; b = b->next) n += b->free;
    return n;
}

} // namespace heap

static uint8_t cmos(uint8_t reg) { outb(0x70, reg); return inb(0x71); }

uint32_t detect_memory_kb() {
    if (const BootInfo* bi = boot::info()) return bi->memory_kb;   // UEFI memory map
    uint32_t ext_kb = cmos(0x30) | (cmos(0x31) << 8);               // 1M..16M (KiB)
    uint32_t high64k = cmos(0x34) | (cmos(0x35) << 8);              // above 16M (64 KiB units)
    if (high64k) return 16 * 1024 + high64k * 64;
    return 1024 + ext_kb;
}

// C++ allocation operators backed by the kernel heap.
void* operator new(size_t n) { return heap::alloc(n); }
void* operator new[](size_t n) { return heap::alloc(n); }
void operator delete(void* p) noexcept { heap::free(p); }
void operator delete[](void* p) noexcept { heap::free(p); }
void operator delete(void* p, size_t) noexcept { heap::free(p); }
void operator delete[](void* p, size_t) noexcept { heap::free(p); }

extern "C" void __cxa_pure_virtual() { for (;;) asm volatile("cli; hlt"); }
