/*
 * NVMe disks (kernel/drivers/nvme/nvme.c)
 */

#ifndef NVME_H
#define NVME_H


// Finds the NVMe controllers (PCI) and registers their namespaces: nvme0, nvme1...
void nvme_init();

#endif
