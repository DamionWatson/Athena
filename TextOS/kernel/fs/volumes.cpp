#include "volumes.h"
#include "vfs.h"
#include "../lib/string.h"
#include "../lib/console.h"

namespace {
partition::Table tables[blockdev::MAX_DISKS];
BlockDevice* root_dev = nullptr;              // the disk holding "/"
constexpr uint32_t TEXTOS_DISK_SIGNATURE = 0x54584F53;   // written by tools/mkimage.py

int index_of(BlockDevice* d) {
    for (int i = 0; i < blockdev::count(); ++i) if (blockdev::get(i) == d) return i;
    return -1;
}

void mount_table(int i, bool allow_root) {
    partition::Table& t = tables[i];
    for (int k = 0; k < t.count; ++k) {
        partition::Partition* p = t.parts[k];
        fs::FileSystem* f = fs::probe(p);
        if (!f) continue;
        bool is_fat = !strncmp(f->type(), "FAT", 3);
        if (allow_root && !fs::mounted() && is_fat) {
            fs::mount("", f, p);
            root_dev = blockdev::get(i);
        } else if (fs::mount(p->name, f, p) != fs::OK) {
            delete f;
        }
    }
}

bool has_textos_signature(BlockDevice* d) {
    uint8_t s[512];
    if (!d->read(0, 1, s)) return false;
    uint32_t sig = s[0x1B8] | (s[0x1B9] << 8) | (s[0x1BA] << 16) | (static_cast<uint32_t>(s[0x1BB]) << 24);
    return sig == TEXTOS_DISK_SIGNATURE;
}
}

namespace volumes {

bool boot_disk_present() {
    for (int i = 0; i < blockdev::count(); ++i)
        if (has_textos_signature(blockdev::get(i))) return true;
    return false;
}

void init() {
    int n = blockdev::count();
    for (int i = 0; i < n; ++i) partition::scan(blockdev::get(i), &tables[i]);
    // Root: the TextOS boot disk if we can recognise it, otherwise the first FAT volume.
    for (int i = 0; i < n && !fs::mounted(); ++i)
        if (has_textos_signature(blockdev::get(i))) mount_table(i, true);
    for (int i = 0; i < n; ++i)
        if (blockdev::get(i) != root_dev) mount_table(i, true);
}

void unmount_disk(BlockDevice* disk) {
    int i = index_of(disk);
    if (i < 0) return;
    for (int k = 0; k < tables[i].count; ++k) {
        const fs::Mount* m = fs::find_mount_for(tables[i].parts[k]);
        if (m && m->name[0]) fs::unmount(m->name);
    }
}

void rescan(BlockDevice* disk) {
    int i = index_of(disk);
    if (i < 0 || disk == root_dev) return;
    unmount_disk(disk);
    partition::release(&tables[i]);
    partition::scan(disk, &tables[i]);
    mount_table(i, false);
}

int disk_count() { return blockdev::count(); }
BlockDevice* disk(int i) { return blockdev::get(i); }

const partition::Table* table(BlockDevice* d) {
    int i = index_of(d);
    return i < 0 ? nullptr : &tables[i];
}

BlockDevice* root_disk() { return root_dev; }

partition::Partition* find_partition(const char* name) {
    for (int i = 0; i < blockdev::count(); ++i)
        for (int k = 0; k < tables[i].count; ++k)
            if (!strcmp(tables[i].parts[k]->name, name)) return tables[i].parts[k];
    return nullptr;
}

const char* mount_point(BlockDevice* part, char* buf, int size) {
    const fs::Mount* m = fs::find_mount_for(part);
    if (!m) return nullptr;
    if (!m->name[0]) ksnprintf(buf, size, "/");
    else ksnprintf(buf, size, "/mnt/%s", m->name);
    return buf;
}

} // namespace volumes
