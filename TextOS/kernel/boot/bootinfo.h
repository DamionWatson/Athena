#pragma once
#include <stdint.h>

// Handed from the UEFI loader (efi/loader.cpp, 64-bit) to the kernel (32-bit).
// Fixed-size fields only, so both compilers lay it out the same way.
// The loader enters the kernel with EAX = BOOTINFO_MAGIC and EBX = its address.
constexpr uint32_t BOOTINFO_MAGIC = 0x55454649;     // "UEFI"
constexpr uint32_t BOOTINFO_VERSION = 1;

struct __attribute__((packed)) BootInfo {
    uint32_t magic;             // BOOTINFO_MAGIC
    uint32_t version;           // BOOTINFO_VERSION
    // Linear framebuffer from the UEFI Graphics Output Protocol (below 4 GiB).
    uint32_t fb_base;
    uint32_t fb_width, fb_height;
    uint32_t fb_pitch;          // bytes per line
    uint32_t fb_format;         // 0: bytes B,G,R,x   1: bytes R,G,B,x
    // Memory: the biggest free block above 1 MiB (for the heap) and the total.
    uint32_t heap_base, heap_size;
    uint32_t memory_kb;
    // A copy of the TextOS boot disk read by the loader (0 if none). The kernel
    // uses it when it has no driver for the real disk, e.g. a USB stick.
    uint32_t ramdisk_base, ramdisk_size;
    uint32_t acpi_rsdp;         // ACPI root pointer (0 if none)
};
