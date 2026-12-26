/*
 *  Copyright 2016 Davide Pianca
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 */

#ifndef PCI_H
#define PCI_H

#include <types.h>
#include <fs/textbuf.h>

#define PCI_MAX_DEVICES 256

#define PCI_BAR_NONE    0
#define PCI_BAR_MEM32   1
#define PCI_BAR_MEM64   2
#define PCI_BAR_IO      3

typedef struct {
    uint64_t addr;
    uint64_t size;
    uint8_t type;           // PCI_BAR_*
    uint8_t prefetch;
} pci_bar_t;

typedef struct {
    uint16_t segment;
    uint8_t bus, dev, func;
    uint16_t vendor, device;
    uint16_t subsys_vendor, subsys_id;
    uint8_t class_code, subclass, progif, revision;
    uint8_t header_type;    // 0 device, 1 PCI bridge, 2 CardBus bridge
    uint8_t multifunction;
    uint8_t irq_line, irq_pin;
    uint8_t secondary, subordinate;     // bridges
    int ecam;               // 4KB configuration space (PCI Express)
    pci_bar_t bar[6];
    const char *driver;     // name of the driver that took it, NULL if none
    volatile uint32_t *msix_table;      // mapped by the first pci_enable_msix
} pci_dev_t;

/*
 * Drivers: a table of the devices they handle; pci_register_driver calls probe for
 * every free device that matches (and for the ones found later, if hotplug comes)
 */
#define PCI_ANY_ID      0xFFFF
#define PCI_ANY_CLASS   0xFF        // also for the subclass and the programming interface

typedef struct pci_id {
    uint16_t vendor, device;        // PCI_ANY_ID: any
    uint8_t class_code, subclass, progif;   // PCI_ANY_CLASS: any
    uint8_t valid;                  // 0 ends the table
} pci_id_t;

#define PCI_DEVICE_ID(v, d)     {(v), (d), PCI_ANY_CLASS, PCI_ANY_CLASS, PCI_ANY_CLASS, 1}
#define PCI_CLASS_ID(c, s, p)   {PCI_ANY_ID, PCI_ANY_ID, (c), (s), (p), 1}
#define PCI_ID_END              {0, 0, 0, 0, 0, 0}

typedef struct pci_driver {
    const char *name;
    const pci_id_t *ids;
    int (*probe)(pci_dev_t *dev, const pci_id_t *id);  // 0: the device is taken
    struct pci_driver *next;
} pci_driver_t;

// Returns how many devices the driver took
int pci_register_driver(pci_driver_t *drv);

void pci_init();
int pci_count();
pci_dev_t *pci_get(int index);
pci_dev_t *pci_find_class(uint8_t class_code, uint8_t subclass, int from);
const char *pci_class_name(uint8_t class_code, uint8_t subclass, uint8_t progif);

// Configuration space (segment 0 through the I/O ports, any segment with ECAM)
uint32_t pci_config_read32(uint16_t seg, uint8_t bus, uint8_t dev, uint8_t func, uint16_t off);
uint16_t pci_config_read16(uint16_t seg, uint8_t bus, uint8_t dev, uint8_t func, uint16_t off);
uint8_t pci_config_read8(uint16_t seg, uint8_t bus, uint8_t dev, uint8_t func, uint16_t off);
void pci_config_write32(uint16_t seg, uint8_t bus, uint8_t dev, uint8_t func, uint16_t off, uint32_t v);
void pci_config_write16(uint16_t seg, uint8_t bus, uint8_t dev, uint8_t func, uint16_t off, uint16_t v);
void pci_config_write8(uint16_t seg, uint8_t bus, uint8_t dev, uint8_t func, uint16_t off, uint8_t v);
// Enable memory decoding separately from bus mastering (DMA).
int pci_enable_memory(pci_dev_t *d);
int pci_enable_busmaster(pci_dev_t *d);
int pci_disable_busmaster(pci_dev_t *d);
// Map a memory BAR into the kernel; mappings currently live for the kernel lifetime.
void *pci_map_bar(pci_dev_t *d, int bar, int write_combining);
// Finds a capability (id) in the list, 0 if missing
uint16_t pci_find_cap(pci_dev_t *d, uint8_t id);
// Message signaled interrupts (with the APIC): 0 on success, -1 if not possible
int pci_enable_msi(pci_dev_t *d, uint8_t vector);
int pci_enable_msix(pci_dev_t *d, int entry, uint8_t vector);
// An MSI/MSI-X vector goes to another local APIC (kernel/arch/x86_64/apic.c irq_set_cpu): 0, -1 if unknown
int pci_msi_retarget(uint8_t vector, uint8_t apic);

/*
 * For devices that change hands while the system runs (kernel/drivers/pci/pci_object.c):
 * the number of vectors the device can have (MSI-X entries, else 1 with MSI,
 * 0: none), vector for its interrupt index, and off again
 */
int pci_irq_count(pci_dev_t *d);
int pci_irq_attach(pci_dev_t *d, int index, uint8_t vector);    // 0 or -1
void pci_irq_detach(pci_dev_t *d, uint8_t vector);
// Bus mastering off and the requests on their way done. May sleep
void pci_stop_dma(pci_dev_t *d);
int pci_can_reset(pci_dev_t *d);
int pci_reset_function(pci_dev_t *d);   // function level reset: 0 or -1. Sleeps

// Text of /proc/pci/devices and /proc/pci/<device>
void pci_text_list(textbuf_t *t);
void pci_text_device(textbuf_t *t, int index);

#endif
