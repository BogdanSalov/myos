#include "amd_internal.h"
#include <drivers/acpi.h>
#include <drivers/iommu.h>
#include <kmsg.h>
#include <drivers/mmio.h>
#include <mm/paging.h>

/* One device-specific allocator for every host buffer and GPU page table.
 * A translated domain must never silently fall back to physical addresses. */
static void quarantine(void *owner){
    amd_gpu_t *g=owner;
    if(g->dev->dma_domain)iommu_domain_quarantine(g->dev->dma_domain);
}
static int healthy(void *owner){
    amd_gpu_t *g=owner;
    if(g->hw_unsafe)return 0;
    /* Boot GPU commands run before the periodic event worker can drain
     * faults. Poll synchronously at publication/completion boundaries. */
    if(g->dma_domain==AMD_DMA_TRANSLATED)iommu_poll_events();
    if(g->dma_domain==AMD_DMA_TRANSLATED &&
       (!g->dev->dma_domain || !iommu_domain_healthy(g->dev->dma_domain) || iommu_domain_faulted(g->dev->dma_domain))){
        printk(KERN_ERR "amdgpu: translated DMA domain faulted; stopping submissions\n");
        amd_quarantine(g);return 0;
    }
    return g->dev->dma_prepared;
}
static void *alloc(void *owner,size_t size,uint64_t mask,uint64_t *bus){
    amd_gpu_t *g=owner;
    if(!healthy(owner))return NULL;
    void *p=pci_dma_alloc(g->dev,size,mask,bus);
    if(!p && g->dev->dma_domain && !iommu_domain_healthy(g->dev->dma_domain))amd_quarantine(g);
    return p;
}
static int release(void *owner,void *cpu,size_t size,uint64_t bus){
    amd_gpu_t *g=owner;
    if(!healthy(owner))return -1;
    int r=pci_dma_free(g->dev,cpu,size,bus);
    if(r)amd_quarantine(g);
    return r;
}
static void install(amd_gpu_t *g){
    g->gart.allocator=(amd_dma_allocator_t){.owner=g,.alloc=alloc,.free=release,.quarantine=quarantine,.healthy=healthy};
}
const char *amd_dma_domain_name(enum amd_dma_domain d){
    switch(d){
        case AMD_DMA_IDENTITY:return "identity (no active remapper observed)";
        case AMD_DMA_TRANSLATED:return "IOMMU translated (device IOVA domain)";
        case AMD_DMA_UNKNOWN:return "IOMMU state unknown";
        default:return "not checked";
    }
}
static enum amd_dma_domain observe(amd_gpu_t *g){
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
        if(ctrl&1U)return g->dma_domain=AMD_DMA_UNKNOWN;
    }
    return count?(g->dma_domain=AMD_DMA_IDENTITY):g->dma_domain;
}

/* The IOMMU code found every unit idle and left it alone, by its startup
 * policy (IVMD ranges, firmware DMA protection) or for a missing feature.
 * Nothing translates then, and all other devices use direct DMA as well. A
 * unit that is active or failed half way is something else. */
static int left_off(enum amd_dma_domain observed){
    if(observed!=AMD_DMA_IDENTITY || iommu_dma_strict() || !iommu_unit_count())return 0;
    for(unsigned i=0;i<iommu_unit_count();i++){
        const iommu_unit_t *u=iommu_unit_get(i);
        if(!u || u->kind!=IOMMU_AMD || (u->state!=IOMMU_DISCOVERED && u->state!=IOMMU_UNSUPPORTED))return 0;
    }
    return 1;
}

/* Bind only after observing all currently supported DMA engines idle.
 * The PCI/IOMMU layer also checks requester aliases, reserved memory,
 * isolation groups and bus-master quiescence. */
enum amd_dma_domain amd_dma_domain_probe(amd_gpu_t *g){
    if(!g || !g->dev || g->hw_unsafe)return AMD_DMA_UNKNOWN;
    if(g->dev->dma_prepared && g->dev->dma_domain){
        if(!iommu_domain_healthy(g->dev->dma_domain)){
            printk(KERN_WARNING "amdgpu: IOMMU blocker: existing domain unhealthy\n");
            return g->dma_domain=AMD_DMA_UNKNOWN;
        }
        g->dma_domain=AMD_DMA_TRANSLATED;install(g);return g->dma_domain;
    }
    enum amd_dma_domain observed=observe(g);
    /* Auto mode on a platform without a remapper still supports direct
     * DMA. A described or live but unavailable remapper is not equivalent. */
    int absent=!iommu_unit_count() && !acpi_find("IVRS") && !acpi_find("DMAR") &&
        observed==AMD_DMA_IDENTITY;
    int off=left_off(observed);
    if(off)printk(KERN_INFO "amdgpu: the IOMMU is off (its policy line in the log tells why), direct DMA like all other devices\n");
    if(iommu_translation_requested() && !off && (!absent || iommu_dma_strict())){
        if(!iommu_translation_available()){
            printk(KERN_WARNING "amdgpu: IOMMU blocker: no kernel-owned translation unit (units=%u observed=%u)\n",iommu_unit_count(),(unsigned)observed);
            for(unsigned i=0;i<iommu_unit_count();i++){
                const iommu_unit_t *u=iommu_unit_get(i);
                if(u)printk(KERN_INFO "amdgpu: IOMMU unit=%u seg=%u state=%u type=0x%x HATDIS=%u ctrl=0x%lx EFR=0x%lx\n",
                    i,(unsigned)u->segment,(unsigned)u->state,(unsigned)u->type,
                    (unsigned)u->host_disabled,u->cap,u->ecap);
            }
            return g->dma_domain=AMD_DMA_UNKNOWN;
        }
        for(unsigned i=0;i<AMD_HUB_COUNT;i++){
            amd_hub_snapshot(g,amd_hubs[i],&g->hubs[i]);
            if(g->hubs[i].state!=AMD_HW_READY || g->hubs[i].enabled_mask){
                printk(KERN_WARNING "amdgpu: IOMMU blocker: hub=%u state=%s VMIDs=0x%x\n",i,
                    amd_hw_status_name(g->hubs[i].state),(unsigned)g->hubs[i].enabled_mask);
                return g->dma_domain=AMD_DMA_UNKNOWN;
            }
        }
        amd_ih_hw_inspect(g);amd_psp_hw_inspect(g);amd_sdma_inspect(g);
        if(g->ih_hw.state!=AMD_HW_READY || g->psp_hw.state!=AMD_HW_READY ||
           !g->psp_hw.ring_empty || !g->sdma_hw.valid || !(g->sdma_hw.status&1U) ||
           ((g->sdma_hw.rb_control|g->sdma_hw.ib_control)&1U) ||
           g->sdma_hw.rptr!=g->sdma_hw.wptr){
            printk(KERN_WARNING "amdgpu: IOMMU blocker: IH=%s PSP=%s empty=%d SDMA valid=%d status=0x%x RB=0x%x IB=0x%x rptr=0x%lx wptr=0x%lx\n",
                amd_hw_status_name(g->ih_hw.state),amd_hw_status_name(g->psp_hw.state),
                g->psp_hw.ring_empty,g->sdma_hw.valid,g->sdma_hw.status,
                g->sdma_hw.rb_control,g->sdma_hw.ib_control,g->sdma_hw.rptr,g->sdma_hw.wptr);
            return g->dma_domain=AMD_DMA_UNKNOWN;
        }
        for(unsigned i=0;i<3;i++){
            const uint32_t regs[]={AMD_IH_CONTROL,AMD_IH_RING1,AMD_IH_RING2};
            uint32_t v=0xffffffffU;
            if(amd_soc15_read(g,AMD_IH_SEG,regs[i],&v)<0 || v==0xffffffffU ||
               (v&(AMD_IH_ENABLE|AMD_IH_INTR))){
                printk(KERN_WARNING "amdgpu: IOMMU blocker: IH reg=0x%x value=0x%x\n",regs[i],v);
                return g->dma_domain=AMD_DMA_UNKNOWN;
            }
        }
        /* Unlike the general PCI prepare helper, do not accept ENOSYS as
         * permission to fall back when translation was requested. */
        iommu_group_info_t group;
        if(!iommu_pci_group(g->dev->segment,g->dev->bus,g->dev->dev,g->dev->func,&group))
            printk(KERN_INFO "amdgpu: IOMMU group=%u members=%u flags=0x%x requester=%04x alias=%04x\n",
                   group.id,group.members,group.flags,group.route.requester,group.route.alias);
        int err=pci_iommu_attach_kernel_gpu(g->dev,&g->dev->dma_domain);
        if(err || !g->dev->dma_domain || !iommu_domain_healthy(g->dev->dma_domain)){
            printk(KERN_WARNING "amdgpu: IOMMU attach failed (%d); DMA disabled\n",err);
            if(g->dev->dma_domain){iommu_domain_quarantine(g->dev->dma_domain);amd_quarantine(g);}
            return g->dma_domain=AMD_DMA_UNKNOWN;
        }
        g->dev->dma_prepared=1;
        g->dma_domain=AMD_DMA_TRANSLATED;
    }else{
        if(observed!=AMD_DMA_IDENTITY){
            printk(KERN_WARNING "amdgpu: IOMMU blocker: direct DMA not proven safe (translation requested=%d)\n",iommu_translation_requested());
            return g->dma_domain=AMD_DMA_UNKNOWN;
        }
        /* Read-only compatibility: no change to firmware BME policy. */
        g->dev->dma_prepared=1;
        g->dma_domain=AMD_DMA_IDENTITY;
    }
    install(g);return g->dma_domain;
}
