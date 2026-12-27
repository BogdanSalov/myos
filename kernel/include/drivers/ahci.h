/*
 * AHCI SATA disks (kernel/drivers/ahci/ahci.c)
 */

#ifndef AHCI_H
#define AHCI_H

#include <fs/textbuf.h>

// Finds the AHCI controllers (PCI) and registers their SATA disks: sda, sdb...
void ahci_init();
void ahci_text(textbuf_t *t);   // for /proc/disks

#endif
