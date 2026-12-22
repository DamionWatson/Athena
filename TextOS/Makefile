# TextOS build. Requires: nasm, g++ (with -m32 support), GNU ld, python3, qemu-system-i386,
# and for the UEFI loader: clang and lld-link (LLVM). Tests of UEFI boot also need
# qemu-system-x86_64 and OVMF firmware.
CXX      ?= g++
LD       ?= ld
OBJCOPY  ?= objcopy
NASM     ?= nasm
PYTHON   ?= python3
QEMU     ?= qemu-system-i386
CLANG    ?= clang++
LLD_LINK ?= lld-link

BUILD    := build
CXXFLAGS := -m32 -march=i686 -std=c++17 -ffreestanding -O2 -Wall -Wextra \
            -fno-exceptions -fno-rtti -fno-pic -fno-pie -fno-stack-protector \
            -fno-threadsafe-statics -fno-asynchronous-unwind-tables \
            -mgeneral-regs-only -nostdlib -nostdinc++
LDFLAGS  := -m elf_i386 -T kernel/linker.ld -nostdlib -z noexecstack --no-warn-rwx-segments

CXX_SRCS := $(shell find kernel -name '*.cpp')
ASM_SRCS := $(shell find kernel -name '*.asm')
OBJS     := $(patsubst %.asm,$(BUILD)/%.o,$(ASM_SRCS)) $(patsubst %.cpp,$(BUILD)/%.o,$(CXX_SRCS))

EFI_CXXFLAGS := -target x86_64-unknown-windows -std=c++17 -O2 -ffreestanding -fno-exceptions -fno-rtti \
                -fno-stack-protector -mno-red-zone -mgeneral-regs-only -fno-builtin -Wall -Wextra
EFI_OBJS := $(BUILD)/efi/loader.obj $(BUILD)/efi/trampoline.obj $(BUILD)/efi/kernel_blob.obj
OVMF_CODE ?= /usr/share/OVMF/OVMF_CODE_4M.fd
OVMF_VARS ?= /usr/share/OVMF/OVMF_VARS_4M.fd

.PHONY: all run run-serial run-uefi test test-storage clean

all: $(BUILD)/textos.img

$(BUILD)/boot.bin: boot/boot.asm
	@mkdir -p $(dir $@)
	$(NASM) -f bin $< -o $@

$(BUILD)/bios16.bin: boot/bios16.asm
	@mkdir -p $(dir $@)
	$(NASM) -f bin $< -o $@

$(BUILD)/kernel/arch/bios_blob.o: $(BUILD)/bios16.bin

$(BUILD)/%.o: %.asm
	@mkdir -p $(dir $@)
	$(NASM) -f elf32 $< -o $@

$(BUILD)/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/kernel.elf: $(OBJS) kernel/linker.ld
	$(LD) $(LDFLAGS) -o $@ $(OBJS)

$(BUILD)/kernel.bin: $(BUILD)/kernel.elf
	$(OBJCOPY) -O binary $< $@

# UEFI loader: a 64-bit PE program with the kernel embedded.
$(BUILD)/efi/loader.obj: efi/loader.cpp efi/efi.h kernel/boot/bootinfo.h
	@mkdir -p $(dir $@)
	$(CLANG) $(EFI_CXXFLAGS) -c $< -o $@

$(BUILD)/efi/trampoline.obj: efi/trampoline.asm
	@mkdir -p $(dir $@)
	$(NASM) -f win64 $< -o $@

$(BUILD)/efi/kernel_blob.obj: efi/kernel_blob.asm $(BUILD)/kernel.bin
	@mkdir -p $(dir $@)
	$(NASM) -f win64 $< -o $@

$(BUILD)/BOOTX64.EFI: $(EFI_OBJS)
	$(LLD_LINK) /nologo /subsystem:efi_application /entry:efi_main /nodefaultlib /out:$@ $(EFI_OBJS)

ROOTFS   := $(shell find rootfs -type f)

$(BUILD)/textos.img: $(BUILD)/boot.bin $(BUILD)/kernel.bin $(BUILD)/BOOTX64.EFI tools/mkimage.py tools/fat16.py $(ROOTFS)
	$(PYTHON) tools/mkimage.py --boot $(BUILD)/boot.bin --kernel $(BUILD)/kernel.bin --efi $(BUILD)/BOOTX64.EFI \
		--files rootfs -o $@

run: $(BUILD)/textos.img
	$(QEMU) -drive format=raw,file=$< -serial stdio

run-serial: $(BUILD)/textos.img     # headless: use the shell from this terminal
	$(QEMU) -drive format=raw,file=$< -display none -serial stdio

run-uefi: $(BUILD)/textos.img   # boot with UEFI firmware (OVMF) instead of the BIOS
	cp $(OVMF_VARS) $(BUILD)/ovmf_vars.fd
	qemu-system-x86_64 -machine q35 -m 256 -drive if=pflash,format=raw,readonly=on,file=$(OVMF_CODE) \
		-drive if=pflash,format=raw,file=$(BUILD)/ovmf_vars.fd -drive format=raw,file=$< -serial stdio

test: $(BUILD)/textos.img
	$(PYTHON) tools/test_os.py $<

# Storage tests with extra FAT32/NTFS/GPT/AHCI disks (Linux; needs mtools, dosfstools, ntfs-3g, gdisk)
$(BUILD)/testdisks/mbr.img: tools/mktestdisks.py
	$(PYTHON) tools/mktestdisks.py $(BUILD)/testdisks

test-storage: $(BUILD)/textos.img $(BUILD)/testdisks/mbr.img
	$(PYTHON) tools/test_os.py $< --testdisks $(BUILD)/testdisks

clean:
	rm -rf $(BUILD)

-include $(OBJS:.o=.d)
