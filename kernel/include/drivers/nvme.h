/*
 * NVMe disks (kernel/drivers/nvme/nvme.c)
 */

#ifndef NVME_H
#define NVME_H

#include <fs/textbuf.h>

// Finds the NVMe controllers (PCI) and registers their namespaces: nvme0, nvme1...
void nvme_init();
void nvme_text(textbuf_t *t);   // for /proc/disks

#endif
