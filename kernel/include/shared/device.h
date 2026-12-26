#ifndef LIB_DEVICE_H
#define LIB_DEVICE_H

#include <types.h>
#include "handle.h"

/*
 * Devices for drivers in user space (kernel/proc/hwdev.c, kernel/proc/interrupt.c;
 * libsys: mx_device_*, mx_interrupt_*, mx_dma_*).
 *
 * device_open gives a handle to one device nobody drives yet: it needs
 * H_SUBJECT_PRIV_DEVICE, everything after it only the handle. So a device
 * manager opens the devices and starts each driver with one handle and no
 * privileges. What a driver does then costs no system calls: registers are
 * mapped memory (device_get_mmio gives a VMO), DMA memory is a VMO that driver,
 * device and client share, and h_signal_wait sleeps for interrupts and clients.
 *
 * A device is a list of resources (registers, I/O ports) and interrupts. Which
 * bus it was found on matters for choosing its driver (h_device_info_t) and
 * for pci_config_*, nothing else. Today all of them come from PCI.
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

#define H_RIGHTS_DEVICE     (H_RIGHT_READ | H_RIGHT_WRITE | H_RIGHT_MAP | H_RIGHT_DUPLICATE | H_RIGHT_TRANSFER)
#define H_RIGHTS_INTERRUPT  (H_RIGHT_READ | H_RIGHT_WRITE | H_RIGHT_TRANSFER | H_RIGHT_WAIT | H_RIGHT_SIGNAL)
#define H_RIGHTS_DMA        (H_RIGHT_READ | H_RIGHT_WRITE | H_RIGHT_TRANSFER)

#define H_RESOURCE_NONE     0
#define H_RESOURCE_MMIO     1       // registers in memory: device_get_mmio
#define H_RESOURCE_IO       2       // I/O ports: device_io_read, device_io_write
#define H_RESOURCE_PREFETCH 1u      // flags: may be mapped write combining

typedef struct h_resource {
    uint64_t addr;                  // its place in the first page of the mapping: addr & 4095
    uint64_t size;
    uint32_t type;                  // H_RESOURCE_*
    uint32_t flags;
} h_resource_t;

typedef struct h_pci_id {
    uint16_t segment;
    uint8_t bus, dev, func;
    uint8_t class_code, subclass, progif, revision;
    uint8_t reserved;
    uint16_t vendor, device;
    uint16_t subsys_vendor, subsys_id;
    uint16_t config_size;           // bytes: 256, or 4096 (PCI Express)
} h_pci_id_t;

#define H_BUS_PCI           1u      // resource i is BAR i

#define H_DEVICE_CAN_RESET  1u      // device_reset works
#define H_DEVICE_TAKEN      2u      // it has a driver (driver)
#define H_DEVICE_RESOURCES  8

typedef struct h_device_info {
    uint32_t bus;                   // H_BUS_*
    uint32_t flags;                 // H_DEVICE_*
    uint32_t interrupts;            // how many device_get_interrupt can give (0: poll it)
    uint32_t reserved;
    char name[24];                  // its place: "pci/00:04.0"
    char driver[16];                // of the kernel, "user" for a driver in user space, or ""
    h_resource_t resource[H_DEVICE_RESOURCES];
    union {                         // what identifies it on its bus
        h_pci_id_t pci;
        uint8_t space[64];
    };
} h_device_info_t;

// device_get_mmio flags
#define H_MMIO_WC           1u      // write combining instead of uncached

/*
 * An interrupt: SIGNALED when it came. It is a state, as for every object: clear
 * it (H_WAIT_CLEAR in h_signal_wait, or h_signal), then serve the device, and only
 * then wait again (a level interrupt can be let through only from there).
 * PEER_CLOSED: the device was closed. PCI sends interrupts as memory writes (MSI):
 * none comes before device_set_dma(1), also from a device without other DMA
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
