; The TextOS kernel (build/kernel.bin), embedded in BOOTX64.EFI.
section .rdata
global kernel_bin_start, kernel_bin_end
kernel_bin_start:
    incbin "build/kernel.bin"
kernel_bin_end:
