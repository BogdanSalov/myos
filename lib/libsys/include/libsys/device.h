#ifndef LIBSYS_DEVICE_H
#define LIBSYS_DEVICE_H

#include <libsys/types.h>
#include <libsys/status.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * libsys: devices for drivers in user space (the kernel's side and the rules:
 * kernel/include/shared/device.h). Drivers are written with lib/libdriver, which
 * does all of this; these are the calls below it.
 *
 * Only setting up costs system calls. Registers are memory (mx_device_get_mmio
 * gives a VMO to map), buffers are VMOs the device, the driver and its clients
 * share without copies, and one mx_object_signal_wait sleeps for all of them.
 */

#define MX_RIGHTS_DEVICE    (MX_RIGHT_READ | MX_RIGHT_WRITE | MX_RIGHT_MAP | MX_RIGHT_DUPLICATE | MX_RIGHT_TRANSFER)
#define MX_RIGHTS_INTERRUPT (MX_RIGHT_READ | MX_RIGHT_WRITE | MX_RIGHT_TRANSFER | MX_RIGHT_WAIT | MX_RIGHT_SIGNAL)
#define MX_RIGHTS_DMA       (MX_RIGHT_READ | MX_RIGHT_WRITE | MX_RIGHT_TRANSFER)

// Takes a device to drive it, index: its place in the list MX_INFO_DEVICES gives: MX_PRIV_DEVICE, MX_ERR_BUSY if it has a
// driver. It is free again when the handles and the mappings of its registers
// are gone; its interrupts and DMA stop with the last handle
mx_status_t mx_device_open(uint32_t index, uint32_t options, mx_handle_t *out);     // options 0
mx_status_t mx_device_get_info(mx_handle_t dev, mx_device_info_t *out);
// Registers (MX_RESOURCE_MMIO) as a VMO: only mx_vmo_map. MX_MMIO_WC: write combining
#define MX_MMIO_WC          1u
mx_status_t mx_device_get_mmio(mx_handle_t dev, uint32_t resource, uint32_t options, mx_handle_t *vmo);
// I/O ports (MX_RESOURCE_IO), width 1, 2 or 4 bytes
mx_status_t mx_device_io_read(mx_handle_t dev, uint32_t resource, uint32_t offset, uint32_t width, uint32_t *value);
mx_status_t mx_device_io_write(mx_handle_t dev, uint32_t resource, uint32_t offset, uint32_t width, uint32_t value);
// The device may do DMA (off after open): only once its rings are set up. PCI
// devices need it for their interrupts too (MSI)
mx_status_t mx_device_set_dma(mx_handle_t dev, int on);
// Puts it in its state after power on (PCI: ~100 ms), before
// mx_device_get_interrupt: a clean start after a driver that died
mx_status_t mx_device_reset(mx_handle_t dev);
// PCI devices only (else MX_ERR_NOT_SUPPORTED). The header (< 0x40) and the MSI
// registers are read only
mx_status_t mx_pci_config_read(mx_handle_t dev, uint32_t offset, uint32_t width, uint32_t *value);
mx_status_t mx_pci_config_write(mx_handle_t dev, uint32_t offset, uint32_t width, uint32_t value);

// Interrupt index (PCI: MSI-X entry, 0 with MSI). MX_SIGNAL_SIGNALED: it came; wait
// with MX_WAIT_CLEAR, serve the device, and only then wait again
mx_status_t mx_device_get_interrupt(mx_handle_t dev, uint32_t index, uint32_t options, mx_handle_t *out);
// Deliver it to this CPU (the one its thread runs on: no interrupt between CPUs)
mx_status_t mx_interrupt_set_cpu(mx_handle_t irq, uint32_t cpu);

// A VMO whose pages are one piece of memory at or below max_addr (UINT64_MAX: anywhere)
mx_status_t mx_vmo_create_contiguous(mx_handle_t dev, uint64_t size, uint64_t max_addr, mx_handle_t *out);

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
mx_status_t mx_dma_pin(mx_handle_t dev, mx_handle_t vmo, uint32_t options, uint64_t offset, uint64_t len,
                       uint64_t max_addr, mx_dma_seg_t *segs, uint32_t max_segs, uint32_t *num_segs,
                       mx_handle_t *out);
mx_status_t mx_dma_unpin(mx_handle_t pin);

#ifdef __cplusplus
}
#endif

#endif
