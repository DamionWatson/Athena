; TextOS UEFI loader: switch from 64-bit long mode (where UEFI runs programs)
; to the 32-bit protected mode the kernel expects, copy the kernel to 0x10000
; and jump to it.
;
; This code is position independent: the loader copies it into a page it
; allocated below 4 GiB (UEFI maps memory 1:1, so the page's address is both
; its virtual and physical address) and calls it after ExitBootServices with
; the Microsoft x64 calling convention:
;     rcx = address of the page (this code)
;     rdx = address of the BootInfo block (below 4 GiB)
;     r8  = address of the kernel image to copy (below 4 GiB)
;     r9  = size of the kernel image in bytes
; The page is 8 KiB: code and data in the first 4 KiB, a stack in the second.
; It never returns.

bits 64
default rel
section .text

global tramp_start, tramp_end

KERNEL_ADDR equ 0x10000
KERNEL_STACK equ 0x90000

tramp_start:
    cli
    lea rsp, [rcx + 0x2000]               ; our own stack (firmware memory may be overwritten)
    mov [rcx + (p_info - tramp_start)], edx
    mov [rcx + (p_src - tramp_start)], r8d
    mov [rcx + (p_size - tramp_start)], r9d

    mov rax, cr4                          ; PCID must be off before paging can be turned off
    and rax, ~(1 << 17)
    mov cr4, rax

    lea rax, [rcx + (gdt - tramp_start)]  ; point the GDT descriptor at this copy's GDT
    mov [rcx + (gdt_desc - tramp_start) + 2], rax
    lgdt [rcx + (gdt_desc - tramp_start)]

    lea rax, [rcx + (compat32 - tramp_start)]
    push qword 0x08                       ; far return into the 32-bit code segment:
    push rax                              ; compatibility mode (still long mode, paging on)
    retfq

bits 32
compat32:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax

    mov eax, cr0                          ; paging off: the CPU leaves long mode
    and eax, 0x7FFFFFFF
    mov cr0, eax
    mov ecx, 0xC0000080                   ; EFER.LME = 0
    rdmsr
    and eax, ~(1 << 8)
    wrmsr
    xor eax, eax                          ; plain 32-bit protected mode: no PAE, no PGE
    mov cr4, eax
    mov cr3, eax

    call .here                            ; ebx = address of this code
.here:
    pop ebx
    sub ebx, .here - tramp_start

    mov esi, [ebx + (p_src - tramp_start)]
    mov ecx, [ebx + (p_size - tramp_start)]
    mov edi, KERNEL_ADDR
    cld
    rep movsb

    mov esp, KERNEL_STACK
    mov eax, 0x55454649                   ; "UEFI": EBX holds the BootInfo address
    mov ebx, [ebx + (p_info - tramp_start)]
    xor edx, edx                          ; no BIOS boot drive
    jmp 0x08:KERNEL_ADDR

align 8
gdt:
    dq 0                                  ; null
    dq 0x00CF9A000000FFFF                 ; 0x08: 32-bit code, base 0, 4 GiB
    dq 0x00CF92000000FFFF                 ; 0x10: 32-bit data, base 0, 4 GiB
gdt_end:
gdt_desc:
    dw gdt_end - gdt - 1
    dq 0                                  ; filled in at run time
p_info dd 0
p_src  dd 0
p_size dd 0
tramp_end:
