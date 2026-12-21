; TextOS real-mode BIOS call thunk (flat binary, runs at 0x7000).
;
; The kernel copies this blob to 0x7000 at boot and calls it (near call, flat
; 32-bit code) to run one BIOS software interrupt, for example INT 13h to read
; a USB stick the PC booted from. It:
;   1. saves the kernel's GDT, IDT, stack and PIC masks,
;   2. points the real-mode IVT entries 0x20-0x2F (where the kernel remapped
;      the PIC) at the BIOS's own IRQ handlers, and slows the PIT back to 18.2 Hz,
;   3. drops to real mode, loads the registers from REGS, runs INT n,
;   4. stores the registers back, returns to protected mode and restores everything.
; Register block at REGS (see kernel/arch/bios.h):
;   +0 eax +4 ebx +8 ecx +12 edx +16 esi +20 edi +24 ebp +28 ds(16) +30 es(16)
;   +32 eflags +36 interrupt number(8) +37 BIOS PIC1 mask(8) +38 BIOS PIC2 mask(8)

[bits 32]
[org 0x7000]

REGS     equ 0x6F00
RM_STACK equ 0x6E00

entry:
    pushad
    pushfd
    cli
    cld
    mov [saved_esp], esp
    sidt [saved_idt]
    sgdt [saved_gdt]
    in al, 0x21
    mov [kernel_mask1], al
    in al, 0xA1
    mov [kernel_mask2], al

    mov esi, 0x20 * 4            ; save IVT[0x20..0x2F]
    mov edi, saved_ivt
    mov ecx, 16
    rep movsd
    mov esi, 0x08 * 4            ; IVT[0x20..0x27] = BIOS IRQ0-7 handlers
    mov edi, 0x20 * 4
    mov ecx, 8
    rep movsd
    mov esi, 0x70 * 4            ; IVT[0x28..0x2F] = BIOS IRQ8-15 handlers
    mov edi, 0x28 * 4
    mov ecx, 8
    rep movsd

    mov al, [REGS + 37]          ; the BIOS's own IRQ masks, but keep the keyboard
    or al, 0x02                  ; masked so key presses wait for the kernel
    out 0x21, al
    mov al, [REGS + 38]
    out 0xA1, al

    mov al, 0x36                 ; PIT channel 0 back to the BIOS rate (divisor 65536)
    out 0x43, al
    xor al, al
    out 0x40, al
    out 0x40, al

    mov al, [REGS + 36]          ; patch the interrupt number into "int n"
    mov [int_insn + 1], al

    lgdt [gdt_desc]
    jmp 0x18:pm16

[bits 16]
pm16:
    mov ax, 0x20
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov eax, cr0
    and eax, 0xFFFFFFFE
    mov cr0, eax
    jmp 0x0000:real_mode

real_mode:
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov sp, RM_STACK
    lidt [rm_idt]

    mov eax, [REGS + 0]
    mov ebx, [REGS + 4]
    mov ecx, [REGS + 8]
    mov edx, [REGS + 12]
    mov esi, [REGS + 16]
    mov edi, [REGS + 20]
    mov ebp, [REGS + 24]
    push word [REGS + 28]
    mov es, [REGS + 30]
    pop ds
    sti
int_insn:
    int 0x13
    cli
    push ds
    push ax
    xor ax, ax
    mov ds, ax
    pop ax
    mov [REGS + 0], eax
    pop word [REGS + 28]
    mov [REGS + 4], ebx
    mov [REGS + 8], ecx
    mov [REGS + 12], edx
    mov [REGS + 16], esi
    mov [REGS + 20], edi
    mov [REGS + 24], ebp
    mov [REGS + 30], es
    pushfd
    pop dword [REGS + 32]

    lgdt [gdt_desc]
    mov eax, cr0
    or eax, 1
    mov cr0, eax
    jmp dword 0x08:pm32

[bits 32]
pm32:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov esp, [saved_esp]
    lgdt [saved_gdt]
    jmp 0x08:.reload             ; reload CS from the kernel's GDT
.reload:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    lidt [saved_idt]

    cld
    mov esi, saved_ivt           ; restore IVT[0x20..0x2F]
    mov edi, 0x20 * 4
    mov ecx, 16
    rep movsd

    mov al, 0x36                 ; PIT back to 1000 Hz (divisor 1193)
    out 0x43, al
    mov al, 0xA9
    out 0x40, al
    mov al, 0x04
    out 0x40, al

    mov al, [kernel_mask1]
    out 0x21, al
    mov al, [kernel_mask2]
    out 0xA1, al

    popfd
    popad
    ret

; ---- data ----
align 8
gdt:
    dq 0                         ; null
    dq 0x00CF9A000000FFFF        ; 0x08: 32-bit code, flat
    dq 0x00CF92000000FFFF        ; 0x10: 32-bit data, flat
    dq 0x00009A000000FFFF        ; 0x18: 16-bit code, base 0, 64 KiB
    dq 0x000092000000FFFF        ; 0x20: 16-bit data, base 0, 64 KiB
gdt_end:
gdt_desc:
    dw gdt_end - gdt - 1
    dd gdt
rm_idt:
    dw 0x3FF
    dd 0

align 4
saved_esp    dd 0
saved_gdt    dw 0
             dd 0
saved_idt    dw 0
             dd 0
kernel_mask1 db 0
kernel_mask2 db 0
align 4
saved_ivt    times 16 dd 0
