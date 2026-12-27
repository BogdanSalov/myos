/*
 * AHCI SATA disks (kernel/drivers/ahci/ahci.c)
 */

#ifndef AHCI_H
#define AHCI_H


// Finds the AHCI controllers (PCI) and registers their SATA disks: sda, sdb...
void ahci_init();

#endif
