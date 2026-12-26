#ifndef LIBSYS_DEVICE_H
#define LIBSYS_DEVICE_H

#include <libsys/types.h>
#include <libsys/status.h>

/*
 * libsys: devices for drivers in user space (the kernel's side and the rules:
 * kernel/include/shared/device.h). Drivers are written with lib/libdriver, which
 * does all of this; these are the calls below it.
 *
 * Only setting up costs system calls. Registers are memory (mx_pci_get_bar gives
 * a VMO to map), buffers are VMOs the device, the driver and its clients share
 * without copies, and one mx_object_signal_wait sleeps for all of them.
 */

#define MX_RIGHTS_PCI       (MX_RIGHT_READ | MX_RIGHT_WRITE | MX_RIGHT_MAP | MX_RIGHT_DUPLICATE | MX_RIGHT_TRANSFER)
#define MX_RIGHTS_INTERRUPT (MX_RIGHT_READ | MX_RIGHT_WRITE | MX_RIGHT_TRANSFER | MX_RIGHT_WAIT | MX_RIGHT_SIGNAL)
#define MX_RIGHTS_DMA       (MX_RIGHT_READ | MX_RIGHT_WRITE | MX_RIGHT_TRANSFER)

#define MX_PCI_BAR_NONE     0u
#define MX_PCI_BAR_MEM      1u          // memory: mx_pci_get_bar
#define MX_PCI_BAR_IO       2u          // I/O ports: mx_pci_io_read, mx_pci_io_write
#define MX_PCI_BAR_PREFETCH 1u          // flags: may be mapped write combining

typedef struct mx_pci_bar {
    uint64_t addr;                      // addr & 4095: where it starts in the VMO
    uint64_t size;
    uint32_t type;                      // MX_PCI_BAR_*
    uint32_t flags;
} mx_pci_bar_t;

#define MX_PCI_EXPRESS      1u          // 4096 bytes of configuration space
#define MX_PCI_CAN_RESET    2u          // mx_pci_reset works
#define MX_PCI_TAKEN        4u          // it has a driver

typedef struct mx_pci_info {
    uint16_t segment;
    uint8_t bus, dev, func;
    uint8_t header_type;
    uint16_t vendor, device;
    uint16_t subsys_vendor, subsys_id;
    uint8_t class_code, subclass, progif, revision;
    uint16_t reserved;
    uint32_t flags;                     // MX_PCI_*
    uint32_t interrupts;                // how many mx_pci_get_interrupt has; 0: poll the device
    mx_pci_bar_t bar[6];
    char driver[16];                    // the kernel's driver, "user", or ""
} mx_pci_info_t;

// The PCI devices, 0, 1...: MX_ERR_NOT_FOUND after the last one
mx_status_t mx_pci_enum(uint32_t index, mx_pci_info_t *out);
// Takes device index to drive it: MX_PRIV_DEVICE, MX_ERR_BUSY if it has a
// driver. It is free again when the handles and the mappings of its registers
// are gone; its interrupts and DMA stop with the last handle
mx_status_t mx_pci_open(uint32_t index, uint32_t options, mx_handle_t *out);    // options 0
mx_status_t mx_pci_get_info(mx_handle_t pci, mx_pci_info_t *out);
// width 1, 2 or 4 bytes. The header (< 0x40) and the MSI registers are read only
mx_status_t mx_pci_config_read(mx_handle_t pci, uint32_t offset, uint32_t width, uint32_t *value);
mx_status_t mx_pci_config_write(mx_handle_t pci, uint32_t offset, uint32_t width, uint32_t value);
// The registers of a memory BAR as a VMO: only mx_vmo_map. MX_PCI_BAR_WC: write combining
#define MX_PCI_BAR_WC       1u
mx_status_t mx_pci_get_bar(mx_handle_t pci, uint32_t bar, uint32_t options, mx_handle_t *vmo);
mx_status_t mx_pci_io_read(mx_handle_t pci, uint32_t bar, uint32_t offset, uint32_t width, uint32_t *value);
mx_status_t mx_pci_io_write(mx_handle_t pci, uint32_t bar, uint32_t offset, uint32_t width, uint32_t value);
// The device may do DMA (off after open): only once its rings are set up
mx_status_t mx_pci_set_master(mx_handle_t pci, int on);
// Function level reset (~100 ms), before mx_pci_get_interrupt: a clean start after a driver that died
mx_status_t mx_pci_reset(mx_handle_t pci);

// Interrupt index (MSI-X entry, 0 with MSI). MX_SIGNAL_SIGNALED: it came; wait
// with MX_WAIT_CLEAR, then look at the device
mx_status_t mx_pci_get_interrupt(mx_handle_t pci, uint32_t index, uint32_t options, mx_handle_t *out);
// Deliver it to this CPU (the one its thread runs on: no interrupt between CPUs)
mx_status_t mx_interrupt_set_cpu(mx_handle_t irq, uint32_t cpu);

// A VMO whose pages are one piece of memory at or below max_addr (UINT64_MAX: anywhere)
mx_status_t mx_vmo_create_contiguous(mx_handle_t pci, uint64_t size, uint64_t max_addr, mx_handle_t *out);

#define MX_DMA_READ         1u          // the device reads the memory
#define MX_DMA_WRITE        2u          // the device writes it

typedef struct mx_dma_seg {
    uint64_t addr;                      // for the device
    uint64_t len;
} mx_dma_seg_t;

// [offset, offset + len) of vmo (whole pages) for the device's DMA: segs gets its
// contiguous pieces. MX_ERR_BUFFER_TOO_SMALL: num_segs says how many there
// are; MX_ERR_OUT_OF_RANGE: a page above max_addr. unpin (which closes the
// handle) promises that the device is done with it; a pin only closed keeps
// the memory until the device is closed
mx_status_t mx_dma_pin(mx_handle_t pci, mx_handle_t vmo, uint32_t options, uint64_t offset, uint64_t len,
                       uint64_t max_addr, mx_dma_seg_t *segs, uint32_t max_segs, uint32_t *num_segs,
                       mx_handle_t *out);
mx_status_t mx_dma_unpin(mx_handle_t pin);

#endif
