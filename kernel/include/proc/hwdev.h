#ifndef PROC_HWDEV_H
#define PROC_HWDEV_H

#include <types.h>
#include <proc/kobject.h>
#include <proc/mutex.h>
#include <shared/device.h>

/*
 * The kernel's side of drivers in user space (shared/device.h): the device
 * object (kernel/proc/hwdev.c) and its interrupts (kernel/proc/interrupt.c).
 * Both know nothing of buses. What finds devices and switches their parts on and
 * off is a hw_bus_t: PCI (kernel/drivers/pci/pci_hwdev.c) today; ports of old
 * PC devices, ACPI or a device tree would be others, with the same drivers above.
 */

struct interrupt;
struct dma_pin;
struct iommu_domain;

/*
 * node: the bus's own device. Calls that change the device come with
 * hwdev_t.lock held (or before anybody else has the node)
 */
typedef struct hw_bus {
    uint32_t type;                                              // MX_BUS_*
    void *(*get)(uint32_t index);                               // NULL after the last one
    void (*info)(void *node, mx_device_info_t *i);               // all but the resources
    int (*resource)(void *node, uint32_t index, mx_resource_t *r);   // 0, or -ENOENT: no such one
    int (*open)(void *node);                                    // -EPERM: the kernel's, -EBUSY: has a driver
    void (*release)(void *node);                                // free for the next open
    int (*set_dma)(void *node, int on);                         // off: returns when it has ended
    int (*domain_open)(void *node, struct iommu_domain **out);
    int (*reset)(void *node);                                   // -ENOSYS: can't
    // Interrupt index of the device arrives at vector / doesn't any more
    int (*irq_attach)(void *node, uint32_t index, uint8_t vector);
    void (*irq_detach)(void *node, uint8_t vector);
    // PCI only, else NULL
    int64_t (*config_read)(void *node, uint32_t off, uint32_t width);
    int (*config_write)(void *node, uint32_t off, uint32_t width, uint32_t value);
} hw_bus_t;

extern const hw_bus_t pci_hw_bus;

typedef struct hwdev {
    kobject_t obj;
    const hw_bus_t *bus;
    void *node;                     // ours from open to destroy
    mutex_t lock;                   // the fields below, and the device's DMA and interrupt setup
    struct iommu_domain *domain;
    int dma_stopped;
    int closed;                     // no handle is left: interrupts and DMA are off for good
    struct interrupt *interrupts;   // attached ones (no references: they leave when they close)
    struct dma_pin *orphans;        // closed without unpin: their pages wait for the end of DMA
} hwdev_t;

// All of dev->interrupts off, their waiters get PEER_CLOSED (dev->lock held)
void interrupts_close(hwdev_t *dev);

struct info_buf;
int device_info(kobject_t *o, struct info_buf *b);      // MX_INFO_DEVICE
void devices_list(struct info_buf *b);                  // MX_INFO_DEVICES: record i is device i of device_open

uint64_t sys_device_open(uint64_t index, uint64_t flags);
uint64_t sys_device_get_mmio(uint64_t h, uint64_t res, uint64_t flags);
uint64_t sys_device_io_read(uint64_t h, uint64_t res, uint64_t off, uint64_t width);
uint64_t sys_device_io_write(uint64_t h, uint64_t res, uint64_t off, uint64_t width, uint64_t value);
uint64_t sys_device_set_dma(uint64_t h, uint64_t on);
uint64_t sys_device_reset(uint64_t h);
uint64_t sys_device_get_interrupt(uint64_t h, uint64_t index, uint64_t flags);
uint64_t sys_pci_config_read(uint64_t h, uint64_t off, uint64_t width);
uint64_t sys_pci_config_write(uint64_t h, uint64_t off, uint64_t width, uint64_t value);
uint64_t sys_interrupt_set_cpu(uint64_t h, uint64_t cpu);
uint64_t sys_vmo_create_contiguous(uint64_t h, uint64_t size, uint64_t max_addr);
uint64_t sys_dma_pin(uint64_t h, uint64_t args);
uint64_t sys_dma_unpin(uint64_t h);

#endif
