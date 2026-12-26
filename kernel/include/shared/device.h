#ifndef LIB_DEVICE_H
#define LIB_DEVICE_H

#include <types.h>
#include "handle.h"

/*
 * Devices for drivers in user space (kernel/drivers/pci/pci_object.c,
 * kernel/proc/interrupt.c; libsys: mx_pci_*, mx_interrupt_*, mx_dma_*).
 *
 * pci_open gives a handle to one PCI function nobody drives yet: it needs
 * H_SUBJECT_PRIV_DEVICE, everything after it only the handle. So a device
 * manager opens the devices and starts each driver with one handle and no
 * privileges. What a driver does then costs no system calls: registers are
 * mapped memory (pci_get_bar gives a VMO), DMA memory is a VMO that driver,
 * device and client share, and h_signal_wait sleeps for interrupts and clients.
 *
 * The device is the driver's while a handle to it is open. When the last one
 * closes (or the driver ends, however it ends) the kernel stops its interrupts
 * and its DMA, and only then frees the memory it could still have written.
 * Another driver can open it once the mappings of its registers are gone too.
 *
 * Without an IOMMU a device can write to any memory: a driver that programs DMA
 * is trusted not to give it wrong addresses. Device addresses are not physical
 * addresses for the program (they are the same number only today).
 */

#define H_RIGHTS_PCI        (H_RIGHT_READ | H_RIGHT_WRITE | H_RIGHT_MAP | H_RIGHT_DUPLICATE | H_RIGHT_TRANSFER)
#define H_RIGHTS_INTERRUPT  (H_RIGHT_READ | H_RIGHT_WRITE | H_RIGHT_TRANSFER | H_RIGHT_WAIT | H_RIGHT_SIGNAL)
#define H_RIGHTS_DMA        (H_RIGHT_READ | H_RIGHT_WRITE | H_RIGHT_TRANSFER)

#define H_PCI_BAR_NONE      0
#define H_PCI_BAR_MEM       1       // memory: pci_get_bar
#define H_PCI_BAR_IO        2       // I/O ports: pci_io_read, pci_io_write
#define H_PCI_BAR_PREFETCH  1u      // h_pci_bar_t flags: may be mapped write combining

typedef struct h_pci_bar {
    uint64_t addr;                  // its place in the first page of the mapping: addr & 4095
    uint64_t size;
    uint32_t type;                  // H_PCI_BAR_*
    uint32_t flags;
} h_pci_bar_t;

#define H_PCI_EXPRESS       1u      // 4096 bytes of configuration space (else 256)
#define H_PCI_CAN_RESET     2u      // pci_reset works
#define H_PCI_TAKEN         4u      // it has a driver (driver)

typedef struct h_pci_info {
    uint16_t segment;
    uint8_t bus, dev, func;
    uint8_t header_type;            // 0: a device (others can't be opened)
    uint16_t vendor, device;
    uint16_t subsys_vendor, subsys_id;
    uint8_t class_code, subclass, progif, revision;
    uint16_t reserved;
    uint32_t flags;                 // H_PCI_*
    uint32_t interrupts;            // how many pci_get_interrupt can give (0: poll it)
    h_pci_bar_t bar[6];
    char driver[16];                // of the kernel, "user" for a driver in user space, or ""
} h_pci_info_t;

// pci_get_bar flags
#define H_PCI_BAR_WC        1u      // write combining instead of uncached

/*
 * An interrupt (MSI or MSI-X vector): SIGNALED when it came. It is a state, as
 * for every object: clear it (H_WAIT_CLEAR in h_signal_wait, or h_signal), then
 * look at the device. PEER_CLOSED: the device was closed
 */

/*
 * dma_pin: the device may use [offset, offset + len) of a VMO, whose pages stay
 * where they are until dma_unpin. segs gets the pieces that are contiguous for
 * the device. The driver promises with dma_unpin that the device is done
 * with them; a pin only closed (the driver died) keeps the pages until the
 * device is closed. EFBIG: a page is above max_addr (the device can't reach it:
 * copy through a vmo_create_contiguous buffer); EMSGSIZE: more than
 * max_segs pieces (num_segs says how many)
 */
#define H_DMA_READ          1u      // the device reads it (the VMO handle needs READ)
#define H_DMA_WRITE         2u      // the device writes it (needs WRITE)

typedef struct h_dma_seg {
    uint64_t addr;                  // for the device
    uint64_t len;
} h_dma_seg_t;

#define H_DMA_PIN_VERSION   1
typedef struct h_dma_pin_args {
    uint32_t size, version;
    int32_t vmo;
    uint32_t options;               // H_DMA_READ | H_DMA_WRITE
    uint64_t offset, len;           // whole pages
    uint64_t max_addr;              // the highest address the device can use
    uint64_t segs;                  // h_dma_seg_t *
    uint32_t max_segs;
    uint32_t num_segs;              // out
} h_dma_pin_args_t;

#endif
