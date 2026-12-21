; The real-mode BIOS call thunk (boot/bios16.asm, built as a flat binary),
; embedded in the kernel. bios::init() copies it to 0x7000.
section .rodata
global bios16_start, bios16_end
bios16_start:
    incbin "build/bios16.bin"
bios16_end:
