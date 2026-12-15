#include "blockdev.h"
#include "../lib/string.h"

namespace {
BlockDevice* disks[blockdev::MAX_DISKS];
int ndisks = 0;
}

namespace blockdev {
void add(BlockDevice* d) { if (ndisks < MAX_DISKS) disks[ndisks++] = d; }
int count() { return ndisks; }
BlockDevice* get(int i) { return i >= 0 && i < ndisks ? disks[i] : nullptr; }
BlockDevice* find(const char* name) {
    for (int i = 0; i < ndisks; ++i) if (!strcmp(disks[i]->name, name)) return disks[i];
    return nullptr;
}
}
