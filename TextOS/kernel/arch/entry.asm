; Kernel entry point. The boot sector (BIOS) or the UEFI loader jumps here in
; 32-bit protected mode with a flat GDT (code 0x08, data 0x10), paging off and
; interrupts disabled. BIOS: EDX = boot drive. UEFI: EAX = 0x55454649 ("UEFI")
; and EBX = address of the BootInfo block (kernel/boot/bootinfo.h).
[bits 32]
section .text.entry
global _start
extern kmain
extern __bss_start, __bss_end, __init_array_start, __init_array_end

_start:
    mov esp, 0x90000
    mov [boot_magic], eax        ; .data survives the BSS wipe
    mov [boot_info], ebx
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
    push dword [boot_info]
    push dword [boot_magic]
    push esi
    call kmain                   ; kmain(boot_drive, magic, info)
.halt:
    cli
    hlt
    jmp .halt

section .data
boot_magic dd 0
boot_info  dd 0
