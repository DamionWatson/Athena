#include "bios.h"
#include "../include/io.h"
#include "../lib/string.h"
#include "../drivers/timer.h"

extern "C" const uint8_t bios16_start[], bios16_end[];

namespace {
constexpr uint32_t THUNK_ADDR = 0x7000;
constexpr uint32_t REGS_ADDR = 0x6F00;

struct __attribute__((packed)) ThunkRegs {
    uint32_t eax, ebx, ecx, edx, esi, edi, ebp;
    uint16_t ds, es;
    uint32_t eflags;
    uint8_t int_no, pic1_mask, pic2_mask;
};

uint8_t bios_mask1 = 0xB8, bios_mask2 = 0x8F;   // typical values, replaced in init()
}

namespace bios {

void init() {
    bios_mask1 = inb(0x21);
    bios_mask2 = inb(0xA1);
    uint32_t size = static_cast<uint32_t>(bios16_end - bios16_start);
    memcpy(low<void>(THUNK_ADDR), bios16_start, size);
}

void call(uint8_t n, Regs& r) {
    auto* t = low<volatile ThunkRegs>(REGS_ADDR);
    t->eax = r.eax; t->ebx = r.ebx; t->ecx = r.ecx; t->edx = r.edx;
    t->esi = r.esi; t->edi = r.edi; t->ebp = r.ebp;
    t->ds = r.ds; t->es = r.es;
    t->int_no = n;
    t->pic1_mask = bios_mask1;
    t->pic2_mask = bios_mask2;

    volatile uint32_t* bios_ticks = low<volatile uint32_t>(0x46C);   // 18.2 Hz BIOS clock
    uint32_t before = *bios_ticks;
    asm volatile("call *%0" :: "r"(THUNK_ADDR) : "memory", "cc");
    uint32_t after = *bios_ticks;
    if (after >= before) timer::add_ms((after - before) * 55);

    r.eax = t->eax; r.ebx = t->ebx; r.ecx = t->ecx; r.edx = t->edx;
    r.esi = t->esi; r.edi = t->edi; r.ebp = t->ebp;
    r.ds = t->ds; r.es = t->es;
    r.eflags = t->eflags;
}

} // namespace bios
