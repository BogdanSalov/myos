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
       (!g->dev->dma_domain || !iommu_domain_healthy(g->dev->dma_domain))){
        printk(KERN_ERR "amdgpu: translated DMA domain faulted; stopping submissions\n");
        amd_quarantine(g);return 0;
    }
    return g->dev->dma_prepared && iommu_domain_live(g->dev->dma_domain);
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
/* Bind only after observing all currently supported DMA engines idle.
 * The PCI/IOMMU layer also checks requester aliases, reserved memory,
 * isolation groups and bus-master quiescence. */
enum amd_dma_domain amd_dma_domain_probe(amd_gpu_t *g){
    if(!g || !g->dev || g->hw_unsafe)return AMD_DMA_UNKNOWN;
    if(g->dev->dma_prepared && g->dev->dma_domain){
        if(!iommu_domain_live(g->dev->dma_domain)){
            printk(KERN_WARNING "amdgpu: IOMMU blocker: existing domain unhealthy\n");
            return g->dma_domain=AMD_DMA_UNKNOWN;
        }
        g->dma_domain=AMD_DMA_TRANSLATED;install(g);return g->dma_domain;
    }
    g->iommu_units=iommu_unit_count();
    {
        if(!iommu_translation_available()){
            printk(KERN_WARNING "amdgpu: IOMMU blocker: no kernel-owned translation unit (units=%u)\n",iommu_unit_count());
            printk(KERN_WARNING "amdgpu: IOMMU startup blockers=0x%x IVinfo=0x%x incompatible-IVMD=%u\n",
                   iommu_startup_blockers(),iommu_ivinfo_low(),iommu_incompatible_ivmd_count());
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
        /* Bind the GPU only after its engines have been observed idle. */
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
    }
    install(g);return g->dma_domain;
}
