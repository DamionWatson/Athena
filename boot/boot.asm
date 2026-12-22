; TextOS stage-1 bootloader (MBR, 512 bytes)
; - loads the kernel from LBA 1 into physical 0x10000 using BIOS INT 13h extensions
; - enables the A20 line, loads a flat GDT and switches to 32-bit protected mode
; - jumps to the kernel entry point at 0x10000
; tools/mkimage.py patches `kernel_sectors` (offset 0x1B0) with the kernel size and
; writes the MBR partition table (0x1BE..0x1FD) describing the FAT16 data partition.

[bits 16]
[org 0x7C00]

KERNEL_SEG   equ 0x1000          ; 0x1000:0000 = physical 0x10000
KERNEL_ADDR  equ 0x10000
CHUNK        equ 32              ; sectors per BIOS read (16 KiB)

start:
    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7C00
    sti
    cld
    mov [boot_drive], dl

    mov ax, 0x0003               ; 80x25 colour text mode
    int 0x10

    mov si, msg_loading
    call print

    mov ah, 0x41                 ; INT 13h extensions present?
    mov bx, 0x55AA
    mov dl, [boot_drive]
    int 0x13
    jc disk_error
    cmp bx, 0xAA55
    jne disk_error

    mov cx, [kernel_sectors]
    test cx, cx
    jz disk_error
    mov word [dap_seg], KERNEL_SEG
    mov word [dap_off], 0
    mov dword [dap_lba], 1

.read_loop:
    test cx, cx
    jz .read_done
    mov ax, cx
    cmp ax, CHUNK
    jbe .count_ok
    mov ax, CHUNK
.count_ok:
    push ax
    push cx
    mov bp, ax
    mov di, 4                    ; tries: USB sticks sometimes fail the first read
.retry:
    mov [dap_count], bp          ; (a failed call may have changed it)
    mov si, dap
    mov ah, 0x42
    mov dl, [boot_drive]
    int 0x13
    jnc .read_ok
    dec di
    jz disk_error
    xor ah, ah                   ; reset the drive, then try again
    mov dl, [boot_drive]
    int 0x13
    jmp .retry
.read_ok:
    pop cx
    pop ax
    sub cx, ax
    add word [dap_lba], ax
    adc word [dap_lba+2], 0
    shl ax, 5                    ; sectors * 512 / 16 = paragraphs
    add [dap_seg], ax
    mov al, '.'
    call putc
    jmp .read_loop

.read_done:
    in al, 0x92                  ; fast A20
    or al, 2
    and al, 0xFE
    out 0x92, al

    cli
    lgdt [gdt_desc]
    mov eax, cr0
    or eax, 1
    mov cr0, eax
    jmp 0x08:pm_entry

disk_error:
    mov si, msg_error
    call print
.hang:
    hlt
    jmp .hang

; ---- real-mode helpers ----
print:                           ; DS:SI -> zero-terminated string
    lodsb
    test al, al
    jz .done
    call putc
    jmp print
.done:
    ret

putc:
    mov ah, 0x0E
    mov bx, 0x0007
    int 0x10
    ret

[bits 32]
pm_entry:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov esp, 0x90000
    movzx edx, byte [boot_drive] ; pass BIOS drive number to the kernel
    jmp KERNEL_ADDR

; ---- data ----
align 8
gdt:
    dq 0                         ; null
    dq 0x00CF9A000000FFFF        ; 0x08: code, base 0, limit 4G, 32-bit
    dq 0x00CF92000000FFFF        ; 0x10: data, base 0, limit 4G, 32-bit
gdt_end:
gdt_desc:
    dw gdt_end - gdt - 1
    dd gdt

dap:
    db 0x10, 0
dap_count: dw 0
dap_off:   dw 0
dap_seg:   dw 0
dap_lba:   dq 0

boot_drive  db 0
msg_loading db "TextOS boot", 0
msg_error   db 13, 10, "Disk error!", 0

times 0x1B0 - ($ - $$) db 0
kernel_sectors dw 0              ; patched by tools/mkimage.py
times 0x1FE - ($ - $$) db 0      ; disk signature + partition table (filled by mkimage.py)
dw 0xAA55
