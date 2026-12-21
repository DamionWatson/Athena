#pragma once
#include "../block/blockdev.h"
#include "../block/partition.h"

// Finds partitions on every disk and mounts the file systems on them.
// The boot volume becomes "/", the rest appear under /mnt/<partition name>.
namespace volumes {
void init();
// Is the TextOS boot disk among the disks the drivers found?
bool boot_disk_present();                                   // call once after the disk drivers
void rescan(BlockDevice* disk);                // after changing a disk's partitions
void unmount_disk(BlockDevice* disk);          // unmount every volume on a disk
int disk_count();
BlockDevice* disk(int i);
const partition::Table* table(BlockDevice* disk);
BlockDevice* root_disk();
partition::Partition* find_partition(const char* name);
const char* mount_point(BlockDevice* part, char* buf, int size);   // nullptr if not mounted
}
