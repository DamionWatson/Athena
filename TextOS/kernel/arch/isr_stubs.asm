; Interrupt entry stubs (kernel/arch/isr_stubs.asm). Every vector pushes (error code, vector number) so the
; C++ dispatcher sees one uniform frame, then the common stub saves registers.
[bits 32]
section .text
extern isr_dispatch
global isr_stub_table
global gdt_flush
global idt_load

%macro ISR_NOERR 1
isr%1:
    push dword 0
    push dword %1
    jmp isr_common
%endmacro

%macro ISR_ERR 1
isr%1:
    push dword %1            ; CPU already pushed the error code
    jmp isr_common
%endmacro

; CPU exceptions 0-31 (8, 10-14, 17, 21, 29, 30 push an error code)
ISR_NOERR 0
ISR_NOERR 1
ISR_NOERR 2
ISR_NOERR 3
ISR_NOERR 4
ISR_NOERR 5
ISR_NOERR 6
ISR_NOERR 7
ISR_ERR   8
ISR_NOERR 9
ISR_ERR   10
ISR_ERR   11
ISR_ERR   12
ISR_ERR   13
ISR_ERR   14
ISR_NOERR 15
ISR_NOERR 16
ISR_ERR   17
ISR_NOERR 18
ISR_NOERR 19
ISR_NOERR 20
ISR_ERR   21
ISR_NOERR 22
ISR_NOERR 23
ISR_NOERR 24
ISR_NOERR 25
ISR_NOERR 26
ISR_NOERR 27
ISR_NOERR 28
ISR_ERR   29
ISR_ERR   30
ISR_NOERR 31
; hardware IRQs 0-15, remapped to vectors 32-47
%assign i 32
%rep 16
ISR_NOERR i
%assign i i+1
%endrep

isr_common:
    pushad                   ; eax, ecx, edx, ebx, esp, ebp, esi, edi
    push ds
    push es
    push fs
    push gs
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    cld
    push esp                 ; argument: InterruptFrame*
    call isr_dispatch
    add esp, 4
    pop gs
    pop fs
    pop es
    pop ds
    popad
    add esp, 8               ; drop vector number and error code
    iretd

; void gdt_flush(const GdtPointer*)
gdt_flush:
    mov eax, [esp + 4]
    lgdt [eax]
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    jmp 0x08:.reload_cs
.reload_cs:
    ret

; void idt_load(const IdtPointer*)
idt_load:
    mov eax, [esp + 4]
    lidt [eax]
    ret

section .rodata
isr_stub_table:
%assign i 0
%rep 48
    dd isr %+ i
%assign i i+1
%endrep
