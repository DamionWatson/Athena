# TextOS build. Requires: nasm, g++ (with -m32 support), GNU ld, python3, qemu-system-i386.
CXX      ?= g++
LD       ?= ld
OBJCOPY  ?= objcopy
NASM     ?= nasm
PYTHON   ?= python3
QEMU     ?= qemu-system-i386

BUILD    := build
CXXFLAGS := -m32 -march=i686 -std=c++17 -ffreestanding -O2 -Wall -Wextra \
            -fno-exceptions -fno-rtti -fno-pic -fno-pie -fno-stack-protector \
            -fno-threadsafe-statics -fno-asynchronous-unwind-tables \
            -mgeneral-regs-only -nostdlib -nostdinc++
LDFLAGS  := -m elf_i386 -T kernel/linker.ld -nostdlib -z noexecstack --no-warn-rwx-segments

CXX_SRCS := $(shell find kernel -name '*.cpp')
ASM_SRCS := $(shell find kernel -name '*.asm')
OBJS     := $(patsubst %.asm,$(BUILD)/%.o,$(ASM_SRCS)) $(patsubst %.cpp,$(BUILD)/%.o,$(CXX_SRCS))

.PHONY: all run run-serial test test-storage clean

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

ROOTFS   := $(shell find rootfs -type f)

$(BUILD)/textos.img: $(BUILD)/boot.bin $(BUILD)/kernel.bin tools/mkimage.py tools/fat16.py $(ROOTFS)
	$(PYTHON) tools/mkimage.py --boot $(BUILD)/boot.bin --kernel $(BUILD)/kernel.bin --files rootfs -o $@

run: $(BUILD)/textos.img
	$(QEMU) -drive format=raw,file=$< -serial stdio

run-serial: $(BUILD)/textos.img     # headless: use the shell from this terminal
	$(QEMU) -drive format=raw,file=$< -display none -serial stdio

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
