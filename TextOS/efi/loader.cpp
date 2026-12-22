// TextOS UEFI loader (\EFI\BOOT\BOOTX64.EFI).
//
// UEFI firmware runs this 64-bit program from the FAT partition of the TextOS
// disk. It prepares what the 32-bit kernel needs and then starts it, so the same
// kernel runs after a BIOS boot and after a UEFI boot:
//   1. picks a graphics mode (UEFI PCs have no VGA text mode; the kernel draws
//      its 80x25 text screen on this framebuffer),
//   2. copies the TextOS boot disk into memory, for PCs where the kernel has no
//      driver for that disk (USB sticks),
//   3. checks the memory the kernel will use and picks a free block for its heap,
//   4. leaves the firmware (ExitBootServices), switches the CPU from 64-bit long
//      mode to 32-bit protected mode (trampoline.asm) and jumps to the kernel,
//      which is embedded in this file.
#include "efi.h"
#include "../kernel/boot/bootinfo.h"

extern "C" const uint8_t kernel_bin_start[], kernel_bin_end[];
extern "C" const uint8_t tramp_start[], tramp_end[];

// The compiler may emit calls to these.
extern "C" void* memcpy(void* d, const void* s, size_t n) {
    auto* dp = static_cast<uint8_t*>(d);
    auto* sp = static_cast<const uint8_t*>(s);
    while (n--) *dp++ = *sp++;
    return d;
}
extern "C" void* memset(void* d, int c, size_t n) {
    auto* dp = static_cast<uint8_t*>(d);
    while (n--) *dp++ = static_cast<uint8_t>(c);
    return d;
}
extern "C" int memcmp(const void* a, const void* b, size_t n) {
    auto* x = static_cast<const uint8_t*>(a);
    auto* y = static_cast<const uint8_t*>(b);
    for (; n; --n, ++x, ++y) if (*x != *y) return *x - *y;
    return 0;
}

namespace {

EFI_SYSTEM_TABLE* ST;
EFI_BOOT_SERVICES* BS;

constexpr uint64_t KERNEL_ADDR = 0x10000;
constexpr uint64_t LOW_END = 0xA0000;            // kernel, .bss and stack live below this
constexpr uint64_t MAX_RAMDISK = 64ull << 20;    // biggest boot disk copied into memory
constexpr uint64_t FOUR_GB = 1ull << 32;
constexpr uint32_t TEXTOS_SIGNATURE = 0x54584F53;   // "SOXT" at MBR offset 0x1B8 (tools/mkimage.py)

void print(const CHAR16* s) { ST->ConOut->OutputString(ST->ConOut, s); }

void print_num(uint64_t v) {
    CHAR16 buf[24];
    int i = 23;
    buf[i] = 0;
    do { buf[--i] = static_cast<CHAR16>(u'0' + v % 10); v /= 10; } while (v);
    print(buf + i);
}

void print_hex(uint64_t v) {
    CHAR16 buf[20];
    int i = 19;
    buf[i] = 0;
    do { buf[--i] = static_cast<CHAR16>(u"0123456789ABCDEF"[v & 15]); v >>= 4; } while (v);
    buf[--i] = u'x';
    buf[--i] = u'0';
    print(buf + i);
}

// Prints an error, waits so it can be read, and gives control back to the firmware.
EFI_STATUS fail(const CHAR16* what, EFI_STATUS status = EFI_LOAD_ERROR) {
    print(u"\r\nTextOS cannot start: ");
    print(what);
    print(u"\r\n");
    BS->Stall(10 * 1000 * 1000);
    return status;
}

// Allocates whole pages below 4 GiB (the kernel is 32-bit and does not use paging).
void* alloc_low(uint64_t bytes) {
    EFI_PHYSICAL_ADDRESS addr = FOUR_GB - 1;
    if (efi_error(BS->AllocatePages(AllocateMaxAddress, EfiLoaderData, (bytes + 4095) / 4096, &addr))) return nullptr;
    return reinterpret_cast<void*>(addr);
}

bool guid_eq(const EFI_GUID& a, const EFI_GUID& b) { return memcmp(&a, &b, sizeof(EFI_GUID)) == 0; }

// ---- graphics ----

bool usable_format(const EFI_GRAPHICS_OUTPUT_MODE_INFORMATION* i) {
    return i->PixelFormat == PixelBlueGreenRedReserved8BitPerColor || i->PixelFormat == PixelRedGreenBlueReserved8BitPerColor;
}

// Keeps the mode the firmware chose (usually the screen's native resolution, so
// the text is sharp and is scaled up on big screens) when it fits 80x25
// characters of 8x16 pixels (640x400). Otherwise picks the smallest mode that does.
void setup_graphics(BootInfo* bi) {
    EFI_GRAPHICS_OUTPUT_PROTOCOL* gop = nullptr;
    if (efi_error(BS->LocateProtocol(&GOP_GUID, nullptr, reinterpret_cast<void**>(&gop))) || !gop) {
        print(u"No graphics output: the screen stays blank; the serial port still works.\r\n");
        return;
    }
    const EFI_GRAPHICS_OUTPUT_MODE_INFORMATION* cur = gop->Mode->Info;
    if (!usable_format(cur) || cur->HorizontalResolution < 640 || cur->VerticalResolution < 400) {
        uint32_t best = gop->Mode->Mode;
        uint64_t best_area = 0;
        for (uint32_t m = 0; m < gop->Mode->MaxMode; ++m) {
            EFI_GRAPHICS_OUTPUT_MODE_INFORMATION* info;
            uint64_t size;
            if (efi_error(gop->QueryMode(gop, m, &size, &info)) || !usable_format(info)) continue;
            uint32_t w = info->HorizontalResolution, h = info->VerticalResolution;
            if (w < 640 || h < 400) continue;
            uint64_t area = static_cast<uint64_t>(w) * h;
            if (!best_area || area < best_area) { best = m; best_area = area; }
        }
        if (best_area) gop->SetMode(gop, best);
    }
    const EFI_GRAPHICS_OUTPUT_MODE_INFORMATION* info = gop->Mode->Info;
    uint64_t fb = gop->Mode->FrameBufferBase;
    if (!usable_format(info) || fb + gop->Mode->FrameBufferSize > FOUR_GB) {
        print(u"The graphics framebuffer cannot be used (format or address): the screen stays blank.\r\n");
        return;
    }
    bi->fb_base = static_cast<uint32_t>(fb);
    bi->fb_width = info->HorizontalResolution;
    bi->fb_height = info->VerticalResolution;
    bi->fb_pitch = info->PixelsPerScanLine * 4;
    bi->fb_format = info->PixelFormat == PixelRedGreenBlueReserved8BitPerColor ? 1 : 0;
}

// ---- boot disk copy ----

uint64_t path_bytes(const EFI_DEVICE_PATH_PROTOCOL* p) {   // without the end node
    uint64_t n = 0;
    for (;;) {
        uint16_t len = static_cast<uint16_t>(p->Length[0] | (p->Length[1] << 8));
        if ((p->Type & 0x7F) == 0x7F || len < 4) return n;
        n += len;
        p = reinterpret_cast<const EFI_DEVICE_PATH_PROTOCOL*>(reinterpret_cast<const uint8_t*>(p) + len);
    }
}

// The whole disk that holds the partition we were loaded from.
EFI_BLOCK_IO_PROTOCOL* find_boot_disk(EFI_HANDLE partition) {
    EFI_DEVICE_PATH_PROTOCOL* part_path;
    if (efi_error(BS->HandleProtocol(partition, &DEVICE_PATH_GUID, reinterpret_cast<void**>(&part_path)))) return nullptr;
    uint64_t part_len = path_bytes(part_path);
    uint64_t count;
    EFI_HANDLE* handles;
    if (efi_error(BS->LocateHandleBuffer(ByProtocol, &BLOCK_IO_GUID, nullptr, &count, &handles))) return nullptr;
    EFI_BLOCK_IO_PROTOCOL* found = nullptr;
    for (uint64_t i = 0; i < count && !found; ++i) {
        EFI_BLOCK_IO_PROTOCOL* bio;
        EFI_DEVICE_PATH_PROTOCOL* path;
        if (efi_error(BS->HandleProtocol(handles[i], &BLOCK_IO_GUID, reinterpret_cast<void**>(&bio)))) continue;
        if (bio->Media->LogicalPartition || !bio->Media->MediaPresent) continue;
        if (efi_error(BS->HandleProtocol(handles[i], &DEVICE_PATH_GUID, reinterpret_cast<void**>(&path)))) continue;
        uint64_t len = path_bytes(path);
        if (len && len < part_len && !memcmp(path, part_path, len)) found = bio;
    }
    BS->FreePool(handles);
    return found;
}

// Reads the TextOS disk (from sector 0 to the end of its last partition) into memory.
void copy_boot_disk(EFI_HANDLE partition, BootInfo* bi) {
    EFI_BLOCK_IO_PROTOCOL* disk = find_boot_disk(partition);
    if (!disk || disk->Media->BlockSize != 512) return;
    auto* mbr = static_cast<uint8_t*>(alloc_low(4096));
    if (!mbr) return;
    uint32_t id = disk->Media->MediaId;
    if (efi_error(disk->ReadBlocks(disk, id, 0, 512, mbr))) return;
    uint32_t sig;
    memcpy(&sig, mbr + 0x1B8, 4);
    if (sig != TEXTOS_SIGNATURE || mbr[510] != 0x55 || mbr[511] != 0xAA) return;   // not a TextOS disk
    uint64_t end = 0;
    for (int i = 0; i < 4; ++i) {
        uint32_t start, sectors;
        memcpy(&start, mbr + 0x1BE + i * 16 + 8, 4);
        memcpy(&sectors, mbr + 0x1BE + i * 16 + 12, 4);
        if (sectors && start + static_cast<uint64_t>(sectors) > end) end = start + static_cast<uint64_t>(sectors);
    }
    uint64_t bytes = end * 512;
    if (!bytes || bytes > MAX_RAMDISK || end - 1 > disk->Media->LastBlock) return;
    auto* buf = static_cast<uint8_t*>(alloc_low(bytes));
    if (!buf) return;
    print(u"Copying the boot disk into memory (");
    print_num(bytes >> 20);
    print(u" MiB)... ");
    constexpr uint64_t CHUNK = 2048;                       // sectors per read (1 MiB)
    for (uint64_t lba = 0; lba < end; lba += CHUNK) {
        uint64_t n = end - lba < CHUNK ? end - lba : CHUNK;
        if (efi_error(disk->ReadBlocks(disk, id, lba, n * 512, buf + lba * 512))) {
            print(u"read error, skipped.\r\n");
            return;
        }
    }
    print(u"done.\r\n");
    bi->ramdisk_base = static_cast<uint32_t>(reinterpret_cast<uint64_t>(buf));
    bi->ramdisk_size = static_cast<uint32_t>(bytes);
}

// ---- memory ----

bool free_after_exit(uint32_t type) {
    // Our own image (LoaderCode) is not needed once the kernel runs; LoaderData
    // holds the boot info, the disk copy and the trampoline, so it is kept.
    return type == EfiConventionalMemory || type == EfiBootServicesCode || type == EfiBootServicesData ||
           type == EfiLoaderCode;
}

struct Range { uint64_t start, end; };

// Checks that the kernel's low memory is free and finds the biggest free block
// between 1 MiB and 4 GiB for its heap. Only computes: safe to run between
// GetMemoryMap and ExitBootServices.
bool plan_memory(const uint8_t* map, uint64_t map_size, uint64_t desc_size, BootInfo* bi, Range* scratch, int max) {
    int n = 0;
    uint64_t total_pages = 0;
    bool low_ok = true;
    for (uint64_t off = 0; off < map_size; off += desc_size) {
        const auto* d = reinterpret_cast<const EFI_MEMORY_DESCRIPTOR*>(map + off);
        uint64_t s = d->PhysicalStart, e = s + d->NumberOfPages * 4096;
        if (d->Type == EfiConventionalMemory || d->Type == EfiBootServicesCode || d->Type == EfiBootServicesData ||
            d->Type == EfiLoaderCode || d->Type == EfiLoaderData || d->Type == EfiACPIReclaimMemory)
            total_pages += d->NumberOfPages;
        bool usable = free_after_exit(d->Type);
        if (!usable && s < LOW_END && e > KERNEL_ADDR) low_ok = false;
        if (!usable || n >= max) continue;
        if (s < 0x100000) s = 0x100000;
        if (e > FOUR_GB) e = FOUR_GB;
        if (s < e) scratch[n++] = {s, e};
    }
    for (int i = 1; i < n; ++i) {                          // sort by start, then merge neighbours
        Range x = scratch[i];
        int j = i - 1;
        while (j >= 0 && scratch[j].start > x.start) { scratch[j + 1] = scratch[j]; --j; }
        scratch[j + 1] = x;
    }
    Range best = {0, 0};
    for (int i = 0; i < n;) {
        Range r = scratch[i++];
        while (i < n && scratch[i].start <= r.end) { if (scratch[i].end > r.end) r.end = scratch[i].end; ++i; }
        if (r.end - r.start > best.end - best.start) best = r;
    }
    uint64_t size = best.end - best.start;
    if (size > 0xFFFFF000ull) size = 0xFFFFF000ull;
    bi->heap_base = static_cast<uint32_t>(best.start);
    bi->heap_size = static_cast<uint32_t>(size);
    bi->memory_kb = static_cast<uint32_t>(total_pages * 4 > 0xFFFFFFFFull ? 0xFFFFFFFFull : total_pages * 4);
    return low_ok && size >= (3u << 20);
}

} // namespace

extern "C" EFI_STATUS efi_main(EFI_HANDLE image, EFI_SYSTEM_TABLE* st) {
    ST = st;
    BS = st->BootServices;
    BS->SetWatchdogTimer(0, 0, 0, nullptr);
    print(u"TextOS UEFI loader\r\n");

    EFI_LOADED_IMAGE_PROTOCOL* li;
    if (efi_error(BS->HandleProtocol(image, &LOADED_IMAGE_GUID, reinterpret_cast<void**>(&li))))
        return fail(u"no loaded image information");

    uint64_t kernel_size = static_cast<uint64_t>(kernel_bin_end - kernel_bin_start);
    if (KERNEL_ADDR + kernel_size > 0x80000) return fail(u"the kernel is too big");

    // Boot info, trampoline and a copy of the kernel, all below 4 GiB.
    auto* tramp = static_cast<uint8_t*>(alloc_low(8192));
    auto* bi = static_cast<BootInfo*>(alloc_low(4096));
    auto* kcopy = static_cast<uint8_t*>(alloc_low(kernel_size));
    if (!tramp || !bi || !kcopy) return fail(u"out of memory below 4 GiB", EFI_OUT_OF_RESOURCES);
    uint64_t tramp_size = static_cast<uint64_t>(tramp_end - tramp_start);
    memcpy(tramp, tramp_start, tramp_size);
    memcpy(kcopy, kernel_bin_start, kernel_size);
    if (reinterpret_cast<uint64_t>(tramp) < LOW_END || reinterpret_cast<uint64_t>(kcopy) < LOW_END)
        return fail(u"memory for the loader overlaps the kernel's area");

    memset(bi, 0, sizeof(BootInfo));
    bi->magic = BOOTINFO_MAGIC;
    bi->version = BOOTINFO_VERSION;
    for (uint64_t i = 0; i < st->NumberOfTableEntries; ++i) {
        const EFI_CONFIGURATION_TABLE& t = st->ConfigurationTable[i];
        uint64_t addr = reinterpret_cast<uint64_t>(t.VendorTable);
        if (addr >= FOUR_GB) continue;
        if (guid_eq(t.VendorGuid, ACPI_20_GUID)) bi->acpi_rsdp = static_cast<uint32_t>(addr);
        else if (guid_eq(t.VendorGuid, ACPI_10_GUID) && !bi->acpi_rsdp) bi->acpi_rsdp = static_cast<uint32_t>(addr);
    }

    copy_boot_disk(li->DeviceHandle, bi);
    print(u"Starting TextOS...\r\n");
    setup_graphics(bi);                                    // after the last message: it may change the mode

    // Memory map + ExitBootServices. The map can change between the two calls,
    // so this is retried; nothing may allocate in between.
    uint64_t map_cap = 64 * 1024;
    auto* map = static_cast<uint8_t*>(alloc_low(map_cap));
    auto* ranges = static_cast<Range*>(alloc_low(512 * sizeof(Range)));
    if (!map || !ranges) return fail(u"out of memory for the memory map", EFI_OUT_OF_RESOURCES);
    for (int attempt = 0;; ++attempt) {
        uint64_t size = map_cap, key, desc_size;
        uint32_t desc_version;
        if (efi_error(BS->GetMemoryMap(&size, reinterpret_cast<EFI_MEMORY_DESCRIPTOR*>(map), &key, &desc_size, &desc_version)))
            return fail(u"cannot read the memory map");
        if (!plan_memory(map, size, desc_size, bi, ranges, 512)) {
            print(u"heap block at ");
            print_hex(bi->heap_base);
            print(u", ");
            print_num(bi->heap_size >> 20);
            print(u" MiB");
            return fail(u"not enough free memory (the kernel needs 64-640 KiB and 3 MiB above 1 MiB free)");
        }
        if (!efi_error(BS->ExitBootServices(image, key))) break;
        if (attempt == 4) return fail(u"ExitBootServices failed");
    }

    // No firmware services from here on. Off to 32-bit mode and the kernel.
    using Trampoline = void (*)(uint64_t page, uint64_t info, uint64_t src, uint64_t size);
    reinterpret_cast<Trampoline>(tramp)(reinterpret_cast<uint64_t>(tramp), reinterpret_cast<uint64_t>(bi),
                                        reinterpret_cast<uint64_t>(kcopy), kernel_size);
    for (;;) asm volatile("hlt");
}
