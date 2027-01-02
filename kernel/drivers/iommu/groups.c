/* Conservative groups over the immutable boot PCI inventory.
 * ACS support AND enablement are required; never enable ACS behind a live
 * driver's back. No quirk overrides, hotplug, ARI or peer-to-peer exceptions. */
#include <drivers/iommu.h>
#include <boot_info.h>
#include <drivers/pci.h>
#include <drivers/acpi.h>
#include <shared/errno.h>
#include <kmsg.h>

#define ACS_CAP 0x000d
#define ACS_REQUIRED 0x001d /* source validation, request/completion redirect, upstream forwarding */

static struct entry {
    iommu_route_t route;
    unsigned parent, flags;
    int endpoint;
} entries[PCI_MAX_DEVICES];
static unsigned ndev;
static unsigned group_flags[PCI_MAX_DEVICES], group_members[PCI_MAX_DEVICES];

static unsigned root(unsigned i) {
    while(entries[i].parent != i) i = entries[i].parent;
    return i;
}
static void join(unsigned a, unsigned b) {
    a = root(a); b = root(b);
    if(a != b) {
        if(a > b) { unsigned tmp=a; a=b; b=tmp; }
        entries[b].parent = a;
    }
}

static int acs_enabled(const pci_dev_t *d) {
    if(!d->ecam) return 0;
    unsigned off = 0x100;
    for(unsigned n=0; off && n<960; n++) {
        if(off < 0x100 || off > 0xffc || (off&3)) return 0;
        uint32_t h = pci_config_read32(d->segment,d->bus,d->dev,d->func,off);
        if(!h || h == 0xffffffffu) return 0;
        if((h&0xffff)==ACS_CAP) {
            if(off > 0xff8) return 0;
            uint32_t acs = pci_config_read32(d->segment,d->bus,d->dev,d->func,off+4);
            return (acs & ACS_REQUIRED) == ACS_REQUIRED &&
                   ((acs>>16) & ACS_REQUIRED) == ACS_REQUIRED;
        }
        unsigned next = h>>20;
        if(next && next<=off) return 0;
        off=next;
    }
    return 0;
}
static int below(const pci_dev_t *p, const pci_dev_t *bridge) {
    return p->segment == bridge->segment && bridge->secondary &&
        bridge->secondary<=bridge->subordinate &&
        p->bus>=bridge->secondary && p->bus<=bridge->subordinate;
}
static int root_bus(const pci_dev_t *d) {
    acpi_info_t *a = acpi_get_info();
    if(!a->necam) return d->segment==0 && d->bus==0;
    for(int i=0;i<a->necam;i++)
        if(a->ecam_segment[i]==d->segment && a->ecam_start[i]==d->bus)
            return 1;
    return 0;
}

void iommu_groups_init(void) {
    ndev=(unsigned)pci_count();
    for(unsigned i=0;i<ndev;i++) {
        pci_dev_t *d=pci_get(i);
        struct entry *e=&entries[i];
        e->parent=i;
        e->endpoint=d->header_type==0 && d->class_code!=6;
        if(!e->endpoint) continue;
        if(iommu_pci_route(d->segment,d->bus,d->dev,d->func,&e->route))
            e->flags|=IOMMU_GROUP_NO_ROUTE;
        else {
            if(e->route.alias!=e->route.requester)
                e->flags|=IOMMU_GROUP_ALIAS;
            /* IVHD System Management or special interrupt policies require
             * platform-specific handling. Do not erase these on attachment. */
            if(e->route.firmware_flags || e->route.acpi_named)
                e->flags|=IOMMU_GROUP_FW_POLICY;
            int irq=iommu_irq_requester_reserved(d->segment,e->route.requester);
            int alias_irq=iommu_irq_requester_reserved(d->segment,e->route.alias);
            if(irq || alias_irq) e->flags|=IOMMU_GROUP_IRQ_SOURCE;
        }
        iommu_reserved_t regions[IOMMU_RESERVED_MAX];
        int reserved=iommu_pci_reserved(d->segment,d->bus,d->dev,d->func,regions,IOMMU_RESERVED_MAX);
        if(reserved>0) {
            e->flags|=IOMMU_GROUP_RESERVED;
            if(reserved>(int)IOMMU_RESERVED_MAX) e->flags|=IOMMU_GROUP_MEMORY_UNVERIFIED;
            for(int n=0;n<reserved && n<(int)IOMMU_RESERVED_MAX;n++) {
                if(regions[n].evidence==BOOT_DMA_CONFLICT || regions[n].evidence==BOOT_DMA_INVALID)
                    e->flags|=IOMMU_GROUP_MEMORY_CONFLICT;
                else if(regions[n].evidence!=BOOT_DMA_RESERVED)
                    e->flags|=IOMMU_GROUP_MEMORY_UNVERIFIED;
            }
        } else if(reserved<0) e->flags|=IOMMU_GROUP_UNKNOWN;
        if(!d->ecam || ndev==PCI_MAX_DEVICES)
            e->flags|=IOMMU_GROUP_UNKNOWN;
        /* Walk actual parent links, not just the outer bridge's bus range. */
        uint8_t bus=d->bus;
        for(unsigned depth=0;;depth++) {
            pci_dev_t *parent=NULL;
            int ambiguous=0;
            for(unsigned j=0;j<ndev;j++) {
                pci_dev_t *b=pci_get(j);
                if(b->segment==d->segment && b->header_type==1 && b->secondary==bus && b->secondary) {
                    if(parent) ambiguous=1;
                    parent=b;
                }
            }
            if(ambiguous || depth>=256 || (parent && (parent->bus>=bus || !below(d,parent)))) {
                e->flags|=IOMMU_GROUP_UNKNOWN; break;
            }
            if(!parent) {
                pci_dev_t tmp=*d; tmp.bus=bus;
                if(!root_bus(&tmp)) e->flags|=IOMMU_GROUP_UNKNOWN;
                /* A conventional PCI function sends its own requester ID only
                 * without a bridge: a PCIe-to-PCI bridge replaces it. */
                if(!pci_find_cap(d,0x10))
                    e->flags|=depth?IOMMU_GROUP_UNKNOWN:IOMMU_GROUP_LEGACY_PCI;
                break;
            }
            if(!acs_enabled(parent)) e->flags|=IOMMU_GROUP_NO_ACS;
            bus=parent->bus;
        }
    }
    for(unsigned i=0;i<ndev;i++) {
        if(!entries[i].endpoint) continue;
        pci_dev_t *a=pci_get(i);
        for(unsigned j=i+1;j<ndev;j++) {
            if(!entries[j].endpoint) continue;
            pci_dev_t *b=pci_get(j);
            if(a->segment!=b->segment) continue;
            if(a->bus==b->bus && a->dev==b->dev) { join(i,j); continue; }
            struct entry *x=&entries[i], *y=&entries[j];
            if(!((x->flags|y->flags)&IOMMU_GROUP_NO_ROUTE) &&
                x->route.unit==y->route.unit &&
                (x->route.alias==y->route.alias || x->route.alias==y->route.requester ||
                 y->route.alias==x->route.requester)) join(i,j);
        }
    }
    for(unsigned k=0;k<ndev;k++) {
        pci_dev_t *b=pci_get(k);
        if(b->header_type!=1 || acs_enabled(b)) continue;
        int first=-1;
        for(unsigned i=0;i<ndev;i++) {
            if(!entries[i].endpoint || !below(pci_get(i),b)) continue;
            if(first<0) first=(int)i;
            else join((unsigned)first,i);
        }
    }
    for(unsigned i=0;i<ndev;i++) if(entries[i].endpoint) {
        unsigned g=root(i);
        group_members[g]++;
        group_flags[g]|=entries[i].flags;
    }
    unsigned total=0, eligible=0;
    for(unsigned i=0;i<ndev;i++) if(group_members[i]) {
        total++;
        if(group_members[i]==1 && !(group_flags[i]&~IOMMU_GROUP_LEGACY_PCI)) eligible++;
        printk(KERN_DEBUG "iommu: group %u members=%u flags=0x%x\n",i,group_members[i],group_flags[i]);
    }
    printk(KERN_INFO "iommu: %u PCI groups, %u singleton candidates\n",total,eligible);
}

int iommu_pci_group(uint16_t segment,uint8_t bus,uint8_t dev,uint8_t fn,
                    iommu_group_info_t *out) {
    if(!out) return -EINVAL;
    for(unsigned i=0;i<ndev;i++) {
        pci_dev_t *d=pci_get(i);
        if(!entries[i].endpoint || d->segment!=segment || d->bus!=bus || d->dev!=dev || d->func!=fn)
            continue;
        unsigned g=root(i);
        *out=(iommu_group_info_t){.id=g,.members=group_members[g],
            .flags=group_flags[g],.member_flags=entries[i].flags,.route=entries[i].route};
        return 0;
    }
    return -ENOENT;
}
