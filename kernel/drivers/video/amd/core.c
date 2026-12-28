/*
 * AMD GPU core: read-only discovery of firmware-initialized hardware.
 * No GPU writes, PCI power changes, resets, or DMA.
 */
#include "amd_internal.h"
#include <drivers/amd_gpu.h>
#include <boot_info.h>
#include <mm/paging.h>
#include <shared/string.h>
#include <kmsg.h>

static amd_gpu_t gpus[PCI_MAX_DEVICES];
static unsigned gpu_count;

static int amd_probe(pci_dev_t *dev, const pci_id_t *id) {
    (void) id;
    const amd_asic_t *asic = amd_find_asic(dev);
    const pci_bar_t *vram = &dev->bar[AMD_VRAM_BAR];
    const pci_bar_t *regs = &dev->bar[AMD_REG_BAR];
    const char *failure = "unsupported display function";
    if(!asic || dev->header_type != 0 || dev->class_code != AMD_DISPLAY_CLASS ||
       gpu_count >= PCI_MAX_DEVICES)
        goto fail;
    failure = "invalid BAR0 or BAR5";
    if(!amd_memory_bar(vram, 1) ||
       !amd_memory_bar(regs, asic->memsize_reg + sizeof(uint32_t)) ||
       regs->prefetch || regs->size > 16ULL * 1024 * 1024)
        goto fail;
    failure = "GPU not in D0 or memory decoding disabled";
    if(!amd_pci_accessible(dev))
        goto fail;

    /* A secondary device may be unposted even in D0. Only touch the boot GPU
     * automatically. amdgpu=probe opts into reading other accessible devices. */
    char arg[16];
    int explicit_probe = cmdline_get("amdgpu", arg, sizeof(arg)) &&
                         strcmp(arg, "probe") == 0;
    failure = "not the firmware framebuffer GPU (use amdgpu=probe to opt in)";
    if(!explicit_probe && !amd_contains_boot_fb(vram))
        goto fail;

    failure = "cannot map register BAR";
    volatile void *mmio = vmm_map_mmio(regs->addr, regs->size, 0);
    if(!mmio)
        goto fail;
    amd_gpu_t *gpu = &gpus[gpu_count];
    *gpu = (amd_gpu_t) { .dev = dev, .asic = asic, .regs = mmio };
    failure = "required IP discovery failed (GPU may not be posted)";
    if(amd_ip_discover(gpu) < 0)
        goto fail;
    gpu_count++;
    unsigned mib = (unsigned) (gpu->vram_size >> 20);
    printk(KERN_INFO "amdgpu: %04x:%02x:%02x.%x %s bootstrap ready, "
           "%s %u MiB, BAR0 0x%lx (%lu bytes), BAR5 0x%lx (%lu bytes)\n",
           dev->segment, dev->bus, dev->dev, dev->func, asic->family,
           asic->integrated ? "UMA VRAM" : "VRAM", mib,
           vram->addr, vram->size, regs->addr, regs->size);
    return 0;

fail:
    printk(KERN_WARNING "amdgpu: %04x:%02x:%02x.%x [%04x:%04x] probe skipped: %s\n",
           dev->segment, dev->bus, dev->dev, dev->func, dev->vendor, dev->device, failure);
    return -1;
}


static void amd_inspect(pci_dev_t *dev, struct props *p) {
    for(unsigned i = 0; i < gpu_count; i++)
        if(gpus[i].dev == dev) {
            amd_inspect_gpu(&gpus[i], p);
            return;
        }
}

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
        const amd_asic_t *asic = amd_find_asic(dev);
        printk(KERN_INFO "amdgpu: found %04x:%02x:%02x.%x [%04x:%04x] rev %02x (%s)\n",
               dev->segment, dev->bus, dev->dev, dev->func, dev->vendor,
               dev->device, dev->revision, asic ? asic->family : "unsupported ASIC");
    }
    pci_register_driver(&amd_driver);
}

void amd_gpu_firmware_init(void) {
    char arg[8];
    int prepare = cmdline_get("amdgpu_prepare", arg, sizeof(arg));
    int test = 0;
    if(cmdline_get("amdgpu_hw", arg, sizeof(arg))) {
        if(strcmp(arg, "tlb") == 0) test = 1;
        if(strcmp(arg, "root") == 0) test = 2;
    }
    for(unsigned i = 0; i < gpu_count; i++) {
        amd_gpu_t *gpu = &gpus[i];
        if(prepare && gpu->asic->device == 0x164c) {
            int ready = amd_prepare_resources(gpu);
            printk(KERN_INFO "amdgpu: %s offline resource preparation: %s\n",
                   gpu->asic->family, ready == 0 ? "ready" : "failed");
            if(ready == 0) {
                int staged = amd_psp_stage_sdma(gpu);
                printk(KERN_INFO "amdgpu: %s SDMA staging: %s\n",
                       gpu->asic->family, staged == 0 ? "CPU buffer ready" : "unavailable");
                amd_hardware_inspect(gpu, test);
                if(staged == 0 && gpu->gart_plan.valid &&
                   gpu->hubs[0].root_test != AMD_HW_RESTORE_FAILED &&
                   gpu->hubs[1].root_test != AMD_HW_RESTORE_FAILED) {
                    int queued = amd_psp_queue_prepare(gpu);
                    printk(KERN_INFO "amdgpu: PSP offline SDMA frame: %s\n",
                           queued == 0 ? "prepared" : "unavailable");
                }
                continue;
            }
        }
        amd_firmware_check(gpu);
        if(test)
            amd_hardware_inspect(gpu, 0);
    }
}
