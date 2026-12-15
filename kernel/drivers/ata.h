#pragma once
#include <stdint.h>

// ATA/IDE disks in PIO mode, LBA28 and LBA48, both channels, master and slave.
// Polled (IRQ14/15 disabled). Found disks are registered as hd0..hd3.
namespace ata {
int init();       // probes all four positions; returns the number of disks found
}
