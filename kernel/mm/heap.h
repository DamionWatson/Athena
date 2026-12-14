#pragma once
#include <stddef.h>
#include <stdint.h>

// Kernel heap: first-fit free list with block splitting and coalescing.
namespace heap {
void init(uintptr_t start, size_t size);
void* alloc(size_t size);
void free(void* p);
size_t total();
size_t used();
size_t free_blocks();
}

// Physical memory size in KiB as reported by CMOS (BIOS data).
uint32_t detect_memory_kb();
