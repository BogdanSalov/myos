#include "amd_internal.h"
#include <drivers/video.h>
#define PCI_COMMAND_MEMORY 0x0002U
#define PCI_CAP_PM 0x01U

int amd_memory_bar(const pci_bar_t *bar, uint64_t min_size) {
    return bar && bar->size && (bar->type == PCI_BAR_MEM32 || bar->type == PCI_BAR_MEM64) &&
           bar->addr != 0 && bar->size >= min_size &&
           bar->size - 1 <= ~(uint64_t) 0 - bar->addr;
}

static uint16_t config16(pci_dev_t *dev, uint16_t offset) {
    return pci_config_read16(dev->segment, dev->bus, dev->dev, dev->func, offset);
}

/* Do not wake a secondary GPU or enable decoding as a side effect of probing. */
int amd_pci_accessible(pci_dev_t *dev) {
    if(!dev)
        return 0;
    uint16_t command = config16(dev, 0x04);
    if(command == 0xffffU || !(command & PCI_COMMAND_MEMORY))
        return 0;
    uint16_t pm = pci_find_cap(dev, PCI_CAP_PM);
    if(pm && (pm > 0xf8U || (config16(dev, pm + 4) & 3U)))
        return 0;
    return 1;
}

/* Test the firmware framebuffer's full physical range without adding addresses. */
int amd_contains_boot_fb(const pci_bar_t *bar) {
    if(!bar || !screen.mem || !screen.buffer_size || screen.phys < bar->addr)
        return 0;
    uint64_t offset = screen.phys - bar->addr;
    return offset < bar->size && screen.buffer_size <= bar->size - offset;
}

