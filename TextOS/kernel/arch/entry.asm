; Kernel entry point. The bootloader jumps here in 32-bit protected mode
; with a flat GDT, interrupts disabled and EDX = BIOS boot drive.
[bits 32]
section .text.entry
global _start
extern kmain
extern __bss_start, __bss_end, __init_array_start, __init_array_end

_start:
    mov esp, 0x90000
    mov esi, edx                 ; keep boot drive across the BSS wipe

    mov edi, __bss_start         ; zero .bss
    mov ecx, __bss_end
    sub ecx, edi
    xor eax, eax
    cld
    rep stosb

    mov ebx, __init_array_start  ; run C++ global constructors
.ctors:
    cmp ebx, __init_array_end
    jae .ctors_done
    call [ebx]
    add ebx, 4
    jmp .ctors
.ctors_done:
    push esi
    call kmain                   ; kmain(uint32_t boot_drive)
.halt:
    cli
    hlt
    jmp .halt
