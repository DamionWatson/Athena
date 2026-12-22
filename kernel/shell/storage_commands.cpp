// Disk and partition commands: disks, parts, mklabel, mkpart, rmpart, format.
#include "shell.h"
#include "../block/blockdev.h"
#include "../block/partition.h"
#include "../fs/vfs.h"
#include "../fs/fat.h"
#include "../fs/exfat.h"
#include "../fs/volumes.h"
#include "../lib/console.h"
#include "../lib/string.h"

namespace {

void print_size(uint32_t sectors) {
    uint32_t mib = sectors / 2048;
    if (mib >= 10240) console::printf("%u GiB", mib / 1024);
    else if (mib) console::printf("%u MiB", mib);
    else console::printf("%u KiB", sectors / 2);
}

BlockDevice* get_disk(const char* name) {
    BlockDevice* d = blockdev::find(name);
    if (!d) console::printf("no such disk: %s (see 'disks')\n", name);
    return d;
}

bool refuse_boot_disk(BlockDevice* d) {
    if (d != volumes::root_disk()) return false;
    console::printf("%s holds the running system (/); TextOS will not change it.\n", d->name);
    return true;
}

// "64M", "2G", "512K", "100" (MiB), "rest"
bool parse_size(const char* s, uint32_t* sectors) {
    if (!strcmp(s, "rest")) { *sectors = 0; return true; }
    char num[16];
    int n = 0;
    while (s[n] >= '0' && s[n] <= '9' && n < 15) { num[n] = s[n]; ++n; }
    num[n] = 0;
    uint32_t v;
    if (!n || !parse_uint(num, &v)) return false;
    char unit = s[n];
    if (unit && s[n + 1]) return false;
    if (unit == 'K' || unit == 'k') *sectors = v * 2;
    else if (unit == 0 || unit == 'M' || unit == 'm') *sectors = v * 2048;
    else if (unit == 'G' || unit == 'g') *sectors = v * 2048 * 1024;
    else return false;
    return *sectors != 0;
}

void show_disk(BlockDevice* d) {
    const partition::Table* t = volumes::table(d);
    console::printf("%s: ", d->name);
    print_size(d->sectors);
    console::printf(", %s, partition table: %s%s\n", d->model, t ? partition::scheme_name(t->scheme) : "?",
                    d == volumes::root_disk() ? "  [boot disk]" : "");
    if (!t || !t->count) { console::write("  (no partitions)\n"); return; }
    console::printf("  %-8s %10s %10s  %-12s %-6s %s\n", "Name", "Start", "Size", "Type", "FS", "Mounted on");
    for (int i = 0; i < t->count; ++i) {
        partition::Partition* p = t->parts[i];
        char mp[24];
        const fs::Mount* m = fs::find_mount_for(p);
        console::printf("  %-8s %10u ", p->name, p->start);
        char size[16];
        uint32_t mib = p->sectors / 2048;
        if (mib) ksnprintf(size, sizeof(size), "%u MiB", mib); else ksnprintf(size, sizeof(size), "%u KiB", p->sectors / 2);
        console::printf("%10s  %-12.12s %-6s %s\n", size, partition::type_name(p), m ? m->fs->type() : "-",
                        volumes::mount_point(p, mp, sizeof(mp)) ? mp : "-");
    }
}

} // namespace

int cmd_disks(int, char**) {
    if (!blockdev::count()) { console::write("No disks found.\n"); return 1; }
    console::printf("%-6s %10s  %-8s %s\n", "Disk", "Size", "Table", "Model");
    for (int i = 0; i < blockdev::count(); ++i) {
        BlockDevice* d = blockdev::get(i);
        const partition::Table* t = volumes::table(d);
        console::printf("%-6s %6u MiB  %-8s %s%s\n", d->name, d->sectors / 2048,
                        t ? partition::scheme_name(t->scheme) : "?", d->model,
                        d == volumes::root_disk() ? "  [boot disk]" : "");
    }
    return 0;
}

int cmd_parts(int argc, char** argv) {
    if (argc > 1) {
        BlockDevice* d = get_disk(argv[1]);
        if (!d) return 1;
        show_disk(d);
        return 0;
    }
    for (int i = 0; i < blockdev::count(); ++i) show_disk(blockdev::get(i));
    return 0;
}

int cmd_mklabel(int argc, char** argv) {
    if (argc < 3 || (strcmp(argv[2], "mbr") && strcmp(argv[2], "gpt"))) {
        console::write("usage: mklabel <disk> mbr|gpt\n");
        return 1;
    }
    BlockDevice* d = get_disk(argv[1]);
    if (!d || refuse_boot_disk(d)) return 1;
    char q[128];
    ksnprintf(q, sizeof(q), "This ERASES every partition on %s (%s, %u MiB).", d->name, d->model, d->sectors / 2048);
    if (!shell::confirm(q)) { console::write("Cancelled.\n"); return 1; }
    volumes::unmount_disk(d);
    int r = partition::create_table(d, argv[2][0] == 'g' ? partition::Scheme::GPT : partition::Scheme::MBR);
    volumes::rescan(d);
    if (r) { console::printf("mklabel: %s\n", fs::strerror(r)); return 1; }
    console::printf("%s now has an empty %s partition table.\n", d->name, argv[2][0] == 'g' ? "GPT" : "MBR");
    return 0;
}

int cmd_mkpart(int argc, char** argv) {
    partition::Kind kind;
    uint32_t size;
    if (argc < 4 || !parse_size(argv[2], &size) || !partition::parse_kind(argv[3], &kind)) {
        console::write("usage: mkpart <disk> <size|rest> fat16|fat32|exfat|ntfs|linux   (size: 64M, 2G, ...)\n");
        return 1;
    }
    BlockDevice* d = get_disk(argv[1]);
    if (!d || refuse_boot_disk(d)) return 1;
    int number = 0;
    int r = partition::add(d, size, kind, &number);
    if (r == fs::ERR_INVALID) { console::printf("mkpart: %s has no partition table; run 'mklabel %s mbr' or 'gpt'\n", d->name, d->name); return 1; }
    if (r == fs::ERR_NO_SPACE) { console::write("mkpart: no free space that large (or no free table slot)\n"); return 1; }
    if (r) { console::printf("mkpart: %s\n", fs::strerror(r)); return 1; }
    volumes::rescan(d);
    char name[16];
    ksnprintf(name, sizeof(name), "%sp%d", d->name, number);
    partition::Partition* p = volumes::find_partition(name);
    console::printf("Created %s (", name);
    print_size(p ? p->sectors : 0);
    console::printf(").");
    if (kind == partition::Kind::FAT16 || kind == partition::Kind::FAT32 || kind == partition::Kind::EXFAT)
        console::printf(" Format it with: format %s %s\n", name,
                        kind == partition::Kind::FAT16 ? "fat16" : kind == partition::Kind::FAT32 ? "fat32" : "exfat");
    else console::putc('\n');
    return 0;
}

int cmd_rmpart(int argc, char** argv) {
    if (argc < 2) { console::write("usage: rmpart <partition>   (e.g. rmpart hd1p2)\n"); return 1; }
    partition::Partition* p = volumes::find_partition(argv[1]);
    if (!p || p->number == 0) { console::printf("rmpart: no such partition: %s (see 'parts')\n", argv[1]); return 1; }
    BlockDevice* d = p->disk;
    if (refuse_boot_disk(d)) return 1;
    int number = p->number;
    char q[128];
    ksnprintf(q, sizeof(q), "Delete partition %s (%u MiB, %s)? Its data will be lost.", p->name, p->sectors / 2048,
              partition::type_name(p));
    if (!shell::confirm(q)) { console::write("Cancelled.\n"); return 1; }
    volumes::unmount_disk(d);
    int r = partition::remove(d, number);
    volumes::rescan(d);
    if (r == fs::ERR_INVALID) { console::write("rmpart: only primary MBR and GPT partitions can be deleted\n"); return 1; }
    if (r) { console::printf("rmpart: %s\n", fs::strerror(r)); return 1; }
    console::printf("Deleted %s.\n", argv[1]);
    return 0;
}

int cmd_format(int argc, char** argv) {
    bool exfat = argc >= 3 && !strcmp(argv[2], "exfat");
    if (argc < 3 || (strcmp(argv[2], "fat16") && strcmp(argv[2], "fat32") && !exfat)) {
        if (argc >= 3 && !strcmp(argv[2], "ntfs")) console::write("format: creating NTFS is not supported (fat16, fat32 or exfat)\n");
        else console::write("usage: format <partition> fat16|fat32|exfat [label]\n");
        return 1;
    }
    partition::Partition* p = volumes::find_partition(argv[1]);
    if (!p) { console::printf("format: no such partition: %s (see 'parts')\n", argv[1]); return 1; }
    if (refuse_boot_disk(p->disk)) return 1;
    int bits = exfat ? 0 : argv[2][3] == '3' ? 32 : 16;
    const char* label = argc > 3 ? argv[3] : (exfat ? "" : "NO NAME");
    char kind[8];
    ksnprintf(kind, sizeof(kind), exfat ? "exFAT" : "FAT%d", bits);
    char q[128];
    ksnprintf(q, sizeof(q), "Format %s (%u MiB) as %s? Everything on it will be erased.", p->name, p->sectors / 2048, kind);
    if (!shell::confirm(q)) { console::write("Cancelled.\n"); return 1; }
    BlockDevice* disk = p->disk;
    int number = p->number;
    volumes::unmount_disk(disk);
    console::write("Formatting...\n");
    int r = exfat ? ExfatFs::format(p, label) : FatFs::format(p, bits, label);
    if (r == fs::OK) r = partition::set_mbr_type(disk, number, exfat ? 0x07 : bits == 32 ? 0x0C : 0x06);
    volumes::rescan(disk);
    if (r == fs::ERR_NO_SPACE) {
        console::printf("format: partition too small for %s%s\n", kind, bits == 32 ? " (needs about 33 MiB; try fat16)" : "");
        return 1;
    }
    if (r == fs::ERR_TOO_BIG) { console::write("format: partition too big for FAT16 (max about 4 GiB; use fat32)\n"); return 1; }
    if (r) { console::printf("format: %s\n", fs::strerror(r)); return 1; }
    char name[16];
    ksnprintf(name, sizeof(name), "%s", argv[1]);
    partition::Partition* np = volumes::find_partition(name);
    char mp[24];
    console::printf("Done. %s is %s", name, kind);
    if (np && volumes::mount_point(np, mp, sizeof(mp))) console::printf(", mounted at %s", mp);
    console::write(".\n");
    return 0;
}
