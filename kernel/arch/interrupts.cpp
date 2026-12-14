#include "interrupts.h"
#include "pic.h"
#include "../lib/console.h"
#include "../drivers/vga.h"

extern "C" const uint32_t isr_stub_table[48];
extern "C" void gdt_flush(const void*);
extern "C" void idt_load(const void*);

namespace {

struct __attribute__((packed)) DescriptorPointer { uint16_t limit; uint32_t base; };

struct __attribute__((packed)) IdtEntry {
    uint16_t offset_low, selector;
    uint8_t zero, flags;
    uint16_t offset_high;
};

// Flat 4 GiB ring-0 code and data segments (same layout the bootloader used).
const uint64_t gdt[3] __attribute__((aligned(8))) = {
    0, 0x00CF9A000000FFFFull, 0x00CF92000000FFFFull,
};
IdtEntry idt[256] __attribute__((aligned(8)));
IrqHandler irq_handlers[16];

const char* const exception_names[32] = {
    "Divide by zero", "Debug", "Non-maskable interrupt", "Breakpoint", "Overflow",
    "Bound range exceeded", "Invalid opcode", "Device not available", "Double fault",
    "Coprocessor segment overrun", "Invalid TSS", "Segment not present", "Stack-segment fault",
    "General protection fault", "Page fault", "Reserved", "x87 floating-point exception",
    "Alignment check", "Machine check", "SIMD floating-point exception", "Virtualization exception",
    "Control protection exception", "Reserved", "Reserved", "Reserved", "Reserved", "Reserved",
    "Reserved", "Hypervisor injection exception", "VMM communication exception",
    "Security exception", "Reserved",
};

void set_gate(int n, uint32_t handler) {
    idt[n].offset_low = handler & 0xFFFF;
    idt[n].offset_high = (handler >> 16) & 0xFFFF;
    idt[n].selector = 0x08;
    idt[n].zero = 0;
    idt[n].flags = 0x8E;     // present, ring 0, 32-bit interrupt gate
}

[[noreturn]] void panic_screen(const InterruptFrame* f) {
    asm volatile("cli");
    console::set_color(vga::WHITE, vga::RED);
    console::clear();
    console::printf("*** KERNEL PANIC: CPU EXCEPTION %u (%s) ***\n\n",
                    f->vector, exception_names[f->vector]);
    console::printf("  EIP=%p  CS=%04x  EFLAGS=%08x  ERR=%08x\n", f->eip, f->cs, f->eflags, f->error_code);
    console::printf("  EAX=%08x EBX=%08x ECX=%08x EDX=%08x\n", f->eax, f->ebx, f->ecx, f->edx);
    console::printf("  ESI=%08x EDI=%08x EBP=%08x\n", f->esi, f->edi, f->ebp);
    if (f->vector == 14) {
        uint32_t cr2;
        asm volatile("mov %%cr2, %0" : "=r"(cr2));
        console::printf("  CR2=%08x (faulting address)\n", cr2);
    }
    console::write("\nThe system has been halted. Restart the computer to continue.\n");
    for (;;) asm volatile("cli; hlt");
}

} // namespace

extern "C" void isr_dispatch(InterruptFrame* f) {
    if (f->vector < 32) panic_screen(f);
    int irq = static_cast<int>(f->vector) - pic::IRQ_BASE;
    if (irq < 0 || irq >= 16) return;
    if (pic::is_spurious(irq)) return;
    if (irq_handlers[irq]) irq_handlers[irq](f);
    pic::eoi(irq);
}

namespace interrupts {

void init() {
    disable();
    DescriptorPointer gp{sizeof(gdt) - 1, reinterpret_cast<uint32_t>(gdt)};
    gdt_flush(&gp);

    for (int i = 0; i < 48; ++i) set_gate(i, isr_stub_table[i]);
    DescriptorPointer ip{sizeof(idt) - 1, reinterpret_cast<uint32_t>(idt)};
    idt_load(&ip);

    pic::init();
}

void set_irq_handler(int irq, IrqHandler h) {
    if (irq < 0 || irq >= 16) return;
    irq_handlers[irq] = h;
    if (h) pic::unmask(irq); else pic::mask(irq);
}

} // namespace interrupts
