#ifndef DRIVERS_PCI_OBJECT_H
#define DRIVERS_PCI_OBJECT_H

#include <types.h>
#include <proc/kobject.h>
#include <proc/mutex.h>
#include <drivers/pci.h>
#include <shared/device.h>

/*
 * The kernel's side of drivers in user space (shared/device.h): the PCI device
 * object (kernel/drivers/pci/pci_object.c) and its interrupts
 * (kernel/proc/interrupt.c)
 */

struct interrupt;
struct dma_pin;

typedef struct pci_object {
    kobject_t obj;
    pci_dev_t *d;                   // taken from the kernel's drivers until destroy
    mutex_t lock;                   // the fields below, and the device's DMA and MSI setup
    int closed;                     // no handle is left: interrupts and DMA are off for good
    struct interrupt *interrupts;   // attached ones (no references: they leave when they close)
    struct dma_pin *orphans;        // closed without unpin: their pages wait for the end of DMA
} pci_object_t;

// All of dev->interrupts off, their waiters get PEER_CLOSED (dev->lock held)
void interrupts_close(pci_object_t *dev);

uint64_t sys_pci_enum(uint64_t index, uint64_t info);
uint64_t sys_pci_open(uint64_t index, uint64_t flags);
uint64_t sys_pci_info(uint64_t h, uint64_t info);
uint64_t sys_pci_config_read(uint64_t h, uint64_t off, uint64_t width);
uint64_t sys_pci_config_write(uint64_t h, uint64_t off, uint64_t width, uint64_t value);
uint64_t sys_pci_get_bar(uint64_t h, uint64_t bar, uint64_t flags);
uint64_t sys_pci_io_read(uint64_t h, uint64_t bar, uint64_t off, uint64_t width);
uint64_t sys_pci_io_write(uint64_t h, uint64_t bar, uint64_t off, uint64_t width, uint64_t value);
uint64_t sys_pci_set_master(uint64_t h, uint64_t on);
uint64_t sys_pci_reset(uint64_t h);
uint64_t sys_pci_get_interrupt(uint64_t h, uint64_t index, uint64_t flags);
uint64_t sys_interrupt_set_cpu(uint64_t h, uint64_t cpu);
uint64_t sys_vmo_create_contiguous(uint64_t h, uint64_t size, uint64_t max_addr);
uint64_t sys_dma_pin(uint64_t h, uint64_t args);
uint64_t sys_dma_unpin(uint64_t h);

#endif
