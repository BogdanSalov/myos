/* Existing driver-state interface; no extra syscall or userspace ABI. */
#include <drivers/iommu.h>
#include <boot_info.h>
#include <drivers/pci.h>
#include <proc/props.h>
#include <shared/string.h>

void iommu_inspect(info_buf_t *b) {
    if(iommu_unit_count()) {
        props_t p={.b=b};
        snprintf(p.device,sizeof(p.device),"iommu/boot");
        prop_flag(&p,"memory inventory",get_boot_info()->has_memory_inventory);
        prop_number(&p,"memory fragments",get_boot_info()->memory_count);
    }
    for(unsigned i=0; i<iommu_unit_count(); i++) {
        const iommu_unit_t *u=iommu_unit_get(i);
        props_t p={.b=b};
        snprintf(p.device,sizeof(p.device),"iommu/%u",i);
        prop_text(&p,"kind","%s",u->kind==IOMMU_INTEL?"Intel VT-d":"AMD-Vi");
        prop_number(&p,"state",u->state);
        prop_number(&p,"page table format",u->format);
        prop_hex(&p,"register base",u->base);
        prop_hex(&p,"segment",u->segment);
        if(u->kind==IOMMU_INTEL) {
            int qi=iommu_vtd_qi_status(i);
            prop_flag(&p,"queued invalidation",qi>0);
            prop_flag(&p,"queue failed",qi<0);
            int ir=iommu_vtd_ir_status(i);
            prop_flag(&p,"interrupt remapping",ir>0);
            prop_flag(&p,"interrupt remapping failed",ir<0);
            prop_number(&p,"live IRTEs",iommu_vtd_ir_count(i));
        }
        prop_flag(&p,"translation available",iommu_translation_unit_available(i));
        iommu_stats_t s;
        if(iommu_stats(i,&s)) continue;
        prop_flag(&p,"remapper failed",s.failed);
        prop_number(&p,"live domains",s.domains);
        prop_number(&p,"maps",s.maps);
        prop_number(&p,"unmaps",s.unmaps);
        prop_number(&p,"mapped pages",s.mapped_pages);
        prop_number(&p,"2 MiB leaves",s.large_2m);
        prop_number(&p,"1 GiB leaves",s.large_1g);
        prop_number(&p,"reserved pages",s.reserved_pages);
        prop_number(&p,"sync operations",s.invalidations);
        prop_number(&p,"sync failures",s.failures);
        prop_number(&p,"faults",s.faults);
        prop_number(&p,"fault overflows",s.overflows);
        if(s.faults) {
            prop_hex(&p,"last requester",s.last_requester);
            prop_hex(&p,"last reason",s.last_reason);
            prop_hex(&p,"last address",s.last_address);
        }
    }
    for(unsigned i=0;i<iommu_irq_source_count();i++) {
        const iommu_irq_source_t *s=iommu_irq_source_get(i);
        props_t p={.b=b};
        snprintf(p.device,sizeof(p.device),"iommu/%u",s->unit);
        prop_part(&p,"%s/%u",s->kind==IOMMU_IRQ_IOAPIC?"ioapic":"hpet",(unsigned)s->handle);
        prop_hex(&p,"source id",s->requester);
        prop_hex(&p,"segment",s->segment);
        prop_hex(&p,"firmware flags",s->firmware_flags);
    }
    for(int i=0; i<pci_count(); i++) {
        pci_dev_t *d=pci_get(i);
        iommu_group_info_t g;
        if(iommu_pci_group(d->segment,d->bus,d->dev,d->func,&g)) continue;
        props_t p={.b=b};
        char place[20];
        pci_dev_name(d,place,sizeof(place));
        snprintf(p.device,sizeof(p.device),"pci/%s",place);
        prop_part(&p,"iommu");
        prop_text(&p,"DMA backend","%s",d->dma_domain?(iommu_domain_healthy(d->dma_domain)?"translated":"quarantined"):"blocked/not attached");
        prop_number(&p,"group",g.id);
        prop_number(&p,"group members",g.members);
        prop_hex(&p,"group flags",g.flags);
        prop_hex(&p,"requester flags",g.member_flags);
        if(!(g.flags & IOMMU_GROUP_NO_ROUTE)) {
            prop_number(&p,"unit",g.route.unit);
            prop_hex(&p,"requester",g.route.requester);
            prop_hex(&p,"alias",g.route.alias);
            prop_hex(&p,"firmware flags",g.route.firmware_flags);
        }
        if(g.flags & IOMMU_GROUP_RESERVED) {
            iommu_reserved_t r[16];
            int n=iommu_pci_reserved(d->segment,d->bus,d->dev,d->func,r,16);
            if(n<0) continue;
            prop_number(&p,"reserved regions",n);
            for(int j=0;j<n && j<16;j++) {
                prop_part(&p,"iommu/rm%u",(unsigned)j);
                prop_hex(&p,"base",r[j].base);
                prop_hex(&p,"last",r[j].last);
                prop_hex(&p,"flags",r[j].flags);
                prop_number(&p,"memory evidence",r[j].evidence);
            }
        }
    }
}
