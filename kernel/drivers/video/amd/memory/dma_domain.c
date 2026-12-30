#include "amd_internal.h"
#include <drivers/acpi.h>
#include <drivers/mmio.h>
#include <mm/paging.h>

/* The coherent allocator currently returns physical addresses. Inspect
 * live IVRS remappers before publishing those addresses to the device. */
const char *amd_dma_domain_name(enum amd_dma_domain d){
    switch(d){
        case AMD_DMA_IDENTITY:return "identity (no active remapper observed)";
        case AMD_DMA_TRANSLATED:return "IOMMU enabled; DMA domain required";
        case AMD_DMA_UNKNOWN:return "IOMMU state unknown";
        default:return "not checked";
    }
}
enum amd_dma_domain amd_dma_domain_probe(amd_gpu_t *g){
    if(!g || !g->dev)return AMD_DMA_UNKNOWN;
    g->iommu_units=0;g->dma_domain=AMD_DMA_UNKNOWN;
    acpi_table_t *t=acpi_find("IVRS");
    if(!t){
        if(acpi_find("DMAR"))return g->dma_domain;
        for(int i=0;i<pci_count();i++){
            const pci_dev_t *d=pci_get(i);
            if(d && d->segment==g->dev->segment && d->class_code==8 && d->subclass==6)
                return g->dma_domain;
        }
        return g->dma_domain=AMD_DMA_IDENTITY;
    }
    if(!t->checksum_ok || !t->data || t->length<48 ||
       amd_le32(t->data+4)!=t->length)return g->dma_domain;
    uint64_t seen[32];unsigned count=0;
    for(uint32_t off=48;off<t->length;){
        if(!amd_range(t->length,off,4))return g->dma_domain;
        const uint8_t *p=t->data+off;
        unsigned len=amd_le16(p+2);
        if(len<4 || !amd_range(t->length,off,len))return g->dma_domain;
        off+=len;
        if(p[0]!=0x10 && p[0]!=0x11 && p[0]!=0x40)continue;
        if(len<(p[0]==0x10?24U:40U))return g->dma_domain;
        if(amd_le16(p+16)!=g->dev->segment)continue;
        uint64_t base=(uint64_t)amd_le32(p+8)|((uint64_t)amd_le32(p+12)<<32);
        if(!base || (base&4095U) || base>AMD_GFX9_MC_MASK-4095U)return g->dma_domain;
        unsigned j=0;while(j<count && seen[j]!=base)j++;
        if(j<count)continue;
        if(count==32)return g->dma_domain;
        seen[count++]=base;g->iommu_units=count;
        void *mmio=vmm_map_mmio(base,4096,0);
        if(!mmio)return g->dma_domain;
        uint64_t ctrl=mmio_read64(mmio,0x18);
        if(ctrl==~(uint64_t)0)return g->dma_domain;
        if(ctrl&1U)return g->dma_domain=AMD_DMA_TRANSLATED;
    }
    return count?(g->dma_domain=AMD_DMA_IDENTITY):g->dma_domain;
}
