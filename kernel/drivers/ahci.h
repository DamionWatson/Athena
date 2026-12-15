#pragma once

// SATA disks on AHCI controllers (polled DMA). Found disks are registered as sd0, sd1, ...
namespace ahci {
int init();       // returns the number of disks found
}
