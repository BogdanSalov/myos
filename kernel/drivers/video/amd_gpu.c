/*
 * AMD GPU bootstrap: firmware-initialized Polaris (GCN 4).
 * This is deliberately a read-only probe, not a display or rendering driver.
 * Never reset, change PCI command/power, write GPU registers, or start DMA here.
 */
#include <drivers/amd_gpu.h>
#include <drivers/pci.h>
#include <drivers/mmio.h>
#include <drivers/video.h>
#include <mm/paging.h>
#include <proc/props.h>
#include <shared/string.h>
#include <kmsg.h>

#define AMD_VENDOR             0x1002
#define AMD_DISPLAY_CLASS      0x03
#define AMD_VRAM_BAR           0
#define AMD_REG_BAR            5
/* BIF CONFIG_MEMSIZE, DWORD index 0x150a; value in MiB on GMC v8. */
#define POLARIS_CONFIG_MEMSIZE (0x150aU * 4U)
#define POLARIS_MAX_VRAM_MIB   65536U
#define PCI_COMMAND_MEMORY     0x0002U
#define PCI_CAP_PM             0x01U

typedef struct {
    pci_dev_t *dev;
    volatile void *regs;
    uint64_t vram_size;
} amd_gpu_t;

/* No allocation and no hardware accesses from inspect. One slot per PCI function. */
static amd_gpu_t gpus[PCI_MAX_DEVICES];
static unsigned gpu_count;

static const char *family(const pci_dev_t *dev) {
    switch(dev->device) {
        case 0x67df: return "Polaris10";
        case 0x67ef: return "Polaris11";
        default: return NULL;
    }
}

static int memory_bar(const pci_bar_t *bar, uint64_t min_size) {
    return (bar->type == PCI_BAR_MEM32 || bar->type == PCI_BAR_MEM64) &&
           bar->addr != 0 && bar->size >= min_size &&
           bar->size - 1 <= ~(uint64_t) 0 - bar->addr;
}

static uint16_t config16(pci_dev_t *dev, uint16_t offset) {
    return pci_config_read16(dev->segment, dev->bus, dev->dev, dev->func, offset);
}

/* Do not wake a secondary GPU or enable decoding as a side effect of probing. */
static int accessible(pci_dev_t *dev) {
    uint16_t command = config16(dev, 0x04);
    if(command == 0xffffU || !(command & PCI_COMMAND_MEMORY))
        return 0;
    uint16_t pm = pci_find_cap(dev, PCI_CAP_PM);
    if(pm && (pm > 0xf8U || (config16(dev, pm + 4) & 3U)))
        return 0;
    return 1;
}

/* Test the firmware framebuffer's full physical range without adding addresses. */
static int contains_boot_fb(const pci_bar_t *bar) {
    if(!screen.mem || !screen.buffer_size || screen.phys < bar->addr)
        return 0;
    uint64_t offset = screen.phys - bar->addr;
    return offset < bar->size && screen.buffer_size <= bar->size - offset;
}

static int amd_probe(pci_dev_t *dev, const pci_id_t *id) {
    (void) id;
    const char *name = family(dev);
    const pci_bar_t *vram = &dev->bar[AMD_VRAM_BAR];
    const pci_bar_t *regs = &dev->bar[AMD_REG_BAR];
    const char *failure = "unsupported display function";
    if(!name || dev->header_type != 0 || dev->class_code != AMD_DISPLAY_CLASS ||
       gpu_count >= PCI_MAX_DEVICES)
        goto fail;
    failure = "invalid BAR0 or BAR5";
    if(!memory_bar(vram, 1) ||
       !memory_bar(regs, POLARIS_CONFIG_MEMSIZE + sizeof(uint32_t)) ||
       regs->prefetch || regs->size > 16ULL * 1024 * 1024)
        goto fail;
    failure = "GPU not in D0 or memory decoding disabled";
    if(!accessible(dev))
        goto fail;

    /* A secondary device may be unposted even in D0. Only touch the boot GPU
     * automatically. amdgpu=probe opts into reading other accessible devices. */
    char arg[16];
    int explicit_probe = cmdline_get("amdgpu", arg, sizeof(arg)) &&
                         strcmp(arg, "probe") == 0;
    failure = "not the firmware framebuffer GPU (use amdgpu=probe to opt in)";
    if(!explicit_probe && !contains_boot_fb(vram))
        goto fail;

    failure = "cannot map register BAR";
    volatile void *mmio = vmm_map_mmio(regs->addr, regs->size, 0);
    if(!mmio)
        goto fail;
    uint32_t mib = mmio_read32(mmio, POLARIS_CONFIG_MEMSIZE);
    failure = "invalid CONFIG_MEMSIZE (GPU may not be posted)";
    if(!mib || mib > POLARIS_MAX_VRAM_MIB)
        goto fail;

    amd_gpu_t *gpu = &gpus[gpu_count++];
    gpu->dev = dev;
    gpu->regs = mmio;
    gpu->vram_size = (uint64_t) mib << 20;
    printk(KERN_INFO "amdgpu: %04x:%02x:%02x.%x %s bootstrap ready, "
           "VRAM %u MiB, BAR0 0x%lx (%lu bytes), BAR5 0x%lx (%lu bytes)\n",
           dev->segment, dev->bus, dev->dev, dev->func, name, mib,
           vram->addr, vram->size, regs->addr, regs->size);
    return 0;

fail:
    printk(KERN_WARNING "amdgpu: %04x:%02x:%02x.%x [%04x:%04x] probe skipped: %s\n",
           dev->segment, dev->bus, dev->dev, dev->func, dev->vendor, dev->device, failure);
    return -1;
}

static void amd_inspect(pci_dev_t *dev, struct props *p) {
    for(unsigned i = 0; i < gpu_count; i++) {
        const amd_gpu_t *gpu = &gpus[i];
        if(gpu->dev != dev)
            continue;
        prop_text(p, "family", "%s", family(dev));
        prop_text(p, "stage", "bootstrap");
        prop_hex(p, "mmio_base", dev->bar[AMD_REG_BAR].addr);
        prop_number(p, "mmio_bytes", dev->bar[AMD_REG_BAR].size);
        prop_hex(p, "vram_aperture_base", dev->bar[AMD_VRAM_BAR].addr);
        prop_number(p, "vram_aperture_bytes", dev->bar[AMD_VRAM_BAR].size);
        prop_number(p, "vram_bytes", gpu->vram_size);
        prop_flag(p, "firmware_framebuffer", contains_boot_fb(&dev->bar[AMD_VRAM_BAR]));
        prop_flag(p, "acceleration", 0);
        return;
    }
}

static const pci_id_t amd_ids[] = {
    {AMD_VENDOR, 0x67df, AMD_DISPLAY_CLASS, PCI_ANY_CLASS, PCI_ANY_CLASS, 1},
    {AMD_VENDOR, 0x67ef, AMD_DISPLAY_CLASS, PCI_ANY_CLASS, PCI_ANY_CLASS, 1},
    PCI_ID_END,
};

static pci_driver_t amd_driver = {
    .name = "amdgpu",
    .ids = amd_ids,
    .probe = amd_probe,
    .inspect = amd_inspect,
};

void amd_gpu_init(void) {
    char arg[16];
    if(cmdline_get("amdgpu", arg, sizeof(arg)) && strcmp(arg, "off") == 0)
        return;

    /* Discover other AMD graphics devices, but do not claim or map them. */
    for(int i = 0; i < pci_count(); i++) {
        pci_dev_t *dev = pci_get(i);
        if(!dev || dev->vendor != AMD_VENDOR || dev->class_code != AMD_DISPLAY_CLASS)
            continue;
        printk(KERN_INFO "amdgpu: found %04x:%02x:%02x.%x [%04x:%04x] rev %02x (%s)\n",
               dev->segment, dev->bus, dev->dev, dev->func, dev->vendor,
               dev->device, dev->revision, family(dev) ? family(dev) : "unsupported ASIC");
    }
    pci_register_driver(&amd_driver);
}
