#include "amd_internal.h"

/* SOC15 NBIO segment 2 (0xd20 DWORDs) + RCC_CONFIG_MEMSIZE (0xc3). */
#define POLARIS_MEMSIZE (0x150aU * 4U)
#define LUCIENNE_MEMSIZE ((AMD_NBIO_SEG2 + AMD_NBIO_MEMSIZE) * 4U)

static const amd_asic_t asics[] = {
    { .device = 0x67df, .family = "Polaris10", .gfx = "GFX8",
      .memsize_reg = POLARIS_MEMSIZE },
    { .device = 0x67ef, .family = "Polaris11", .gfx = "GFX8",
      .memsize_reg = POLARIS_MEMSIZE },
    { .device = AMD_DEVICE_LUCIENNE, .family = "Lucienne", .gfx = "GFX9",
      .memsize_reg = LUCIENNE_MEMSIZE, .integrated = 1,
      /* Expected IP families from Renoir/Lucienne, not a live IP discovery ROM. */
      .ip_versions = { [AMD_IP_NBIO] = "SOC15", [AMD_IP_GMC] = "9",
          [AMD_IP_PSP] = "12", [AMD_IP_IH] = "4", [AMD_IP_SDMA] = "4",
          [AMD_IP_GFX] = "9.3", [AMD_IP_DISPLAY] = "DCN2",
          [AMD_IP_SMU] = "12", [AMD_IP_VCN] = "2" },
      .sdma_firmware = "/system/firmware/amdgpu/renoir_sdma.bin" },
};

const pci_id_t amd_ids[] = {
    {AMD_VENDOR, 0x67df, AMD_DISPLAY_CLASS, PCI_ANY_CLASS, PCI_ANY_CLASS, 1},
    {AMD_VENDOR, 0x67ef, AMD_DISPLAY_CLASS, PCI_ANY_CLASS, PCI_ANY_CLASS, 1},
    {AMD_VENDOR, AMD_DEVICE_LUCIENNE, AMD_DISPLAY_CLASS, PCI_ANY_CLASS, PCI_ANY_CLASS, 1},
    PCI_ID_END,
};

const amd_asic_t *amd_find_asic(const pci_dev_t *dev) {
    if(!dev || dev->vendor != AMD_VENDOR || dev->class_code != AMD_DISPLAY_CLASS)
        return NULL;
    for(unsigned i = 0; i < sizeof(asics) / sizeof(asics[0]); i++)
        if(asics[i].device == dev->device)
            return &asics[i];
    return NULL;
}
