#include <kmsg.h>
/*
 * PCI as a source of devices for drivers in user space (hw_bus_t of
 * kernel/include/proc/hwdev.h). A device is one function; it is taken like a
 * kernel driver takes it with probe (pci_dev_t.driver). A driver may change what
 * belongs to its device alone: the header (BARs, decoding) and the MSI
 * registers in the configuration space stay the kernel's.
 */

#include <proc/hwdev.h>
#include <proc/mutex.h>
#include <drivers/pci.h>
#include <drivers/dma_mem.h>
#include <drivers/iommu.h>
#include <shared/string.h>
#include <shared/errno.h>

#define CLASS_BRIDGE    0x06

static const char user_driver[] = "user";
static mutex_t open_lock = MUTEX_INIT;      // who takes a device (pci_dev_t.driver)

static void *bus_get(uint32_t index) {
    return index < PCI_MAX_DEVICES ? pci_get((int) index) : NULL;
}

static void bus_info(void *node, mx_device_info_t *i) {
    pci_dev_t *d = node;
    strcpy(i->name, "pci/");
    pci_dev_name(d, i->name + 4, sizeof(i->name) - 4);
    i->pci.segment = d->segment;
    i->pci.bus = d->bus;
    i->pci.dev = d->dev;
    i->pci.func = d->func;
    i->pci.vendor = d->vendor;
    i->pci.device = d->device;
    i->pci.subsys_vendor = d->subsys_vendor;
    i->pci.subsys_id = d->subsys_id;
    i->pci.class_code = d->class_code;
    i->pci.subclass = d->subclass;
    i->pci.progif = d->progif;
    i->pci.revision = d->revision;
    i->pci.config_size = d->ecam ? 4096 : 256;
    const char *driver = __atomic_load_n(&d->driver, __ATOMIC_ACQUIRE);     // a constant string
    if(driver) {
        i->flags |= MX_DEVICE_TAKEN;
        snprintf(i->driver, sizeof(i->driver), "%s", driver);
    }
    if(pci_can_reset(d))
        i->flags |= MX_DEVICE_CAN_RESET;
    i->interrupts = pci_irq_count(d);
}

static int bus_resource(void *node, uint32_t index, mx_resource_t *r) {
    pci_dev_t *d = node;
    if(index >= 6 || d->bar[index].type == PCI_BAR_NONE || d->bar[index].addr == 0 || d->bar[index].size == 0)
        return -ENOENT;
    r->addr = d->bar[index].addr;
    r->size = d->bar[index].size;
    r->type = d->bar[index].type == PCI_BAR_IO ? MX_RESOURCE_IO : MX_RESOURCE_MMIO;
    r->flags = d->bar[index].prefetch ? MX_RESOURCE_PREFETCH : 0;
    return 0;
}

static int bus_open(void *node) {
    pci_dev_t *d = node;
    // Bridges stay the kernel's: other devices are behind them
    if(d->header_type != 0 || d->class_code == CLASS_BRIDGE)
        return -EPERM;
    mutex_lock(&open_lock);
    int busy = d->driver != NULL;
    if(!busy)
        d->driver = user_driver;
    mutex_unlock(&open_lock);
    if(busy)
        return -EBUSY;
    if(pci_stop_dma_checked(d)) {
        /* Cannot prove that firmware DMA has stopped. Keep it visibly
         * quarantined rather than claiming a live userspace driver. */
        static const char quarantined[] = "dma-quarantine";
        __atomic_store_n(&d->driver, quarantined, __ATOMIC_RELEASE);
        return -EIO;
    }
    uint16_t decode = 0;
    for(int i = 0; i < 6; i++)
        if(d->bar[i].type != PCI_BAR_NONE && d->bar[i].addr)
            decode |= d->bar[i].type == PCI_BAR_IO ? 1 : 2;
    pci_config_write16(d->segment, d->bus, d->dev, d->func, 0x04,
                       pci_config_read16(d->segment, d->bus, d->dev, d->func, 0x04) | decode);
    return 0;
}

static void bus_release(void *node) {
    pci_dev_t *d=node;
    d->dma_domain=NULL;
    d->dma_prepared=0;
    __atomic_store_n(&d->driver, NULL, __ATOMIC_RELEASE);
}

static int bus_set_dma(void *node, int on) {
    if(on)
        return pci_enable_busmaster(node) < 0 ? -EIO : 0;
    return pci_stop_dma_checked(node) ? -EIO : 0;
}

/* An address translation service, page requests or PASIDs the firmware left on:
 * the domain of a kernel driver has neither, and the device is stopped here. */
static int ats_off(pci_dev_t *d,unsigned reg,unsigned bit,unsigned id) {
    uint16_t ctl=pci_config_read16(d->segment,d->bus,d->dev,d->func,reg);
    if(ctl==0xffff) return -EIO;
    if(!(ctl&bit)) return 0;
    pci_config_write16(d->segment,d->bus,d->dev,d->func,reg,ctl&~bit);
    ctl=pci_config_read16(d->segment,d->bus,d->dev,d->func,reg);
    printk(KERN_INFO "iommu: %04x:%02x:%02x.%x capability 0x%x was on, now %s\n",
        d->segment,d->bus,d->dev,d->func,id,(ctl&bit)?"still on":"off");
    return (ctl&bit)?-ENOSYS:0;
}

/* A driver in user space: one function without multifunction siblings, no
 * requester alias, no ATS/PRI/PASID/SR-IOV/ARI capabilities. It is trusted,
 * this is not device assignment.
 * A driver of the kernel (kernel_client): any function that sends its own
 * requester ID. What is refused here gets direct DMA, which is worse. */
static int pci_iommu_attach_mode(pci_dev_t *d, iommu_domain_t **out,int kernel_client) {
    *out = NULL;
    if(!iommu_translation_requested()) return 0;
    if(!iommu_translation_available() || !d->ecam || d->header_type ||
       (!kernel_client && (d->multifunction || d->func))) {
        printk(KERN_INFO "iommu: %04x:%02x:%02x.%x attach prerequisites: unit=%d ECAM=%d header=%u multifunction=%u\n",
            d->segment,d->bus,d->dev,d->func,iommu_translation_available(),!!d->ecam,
            (unsigned)d->header_type,(unsigned)d->multifunction);
        return -ENOSYS;
    }
    unsigned off = 0x100;
    for(unsigned n = 0; off && n < 960; n++) {
        if(off < 0x100 || off > 0xffc || (off & 3)) return -EINVAL;
        uint32_t h = pci_config_read32(d->segment, d->bus, d->dev, d->func, off);
        if(!h) { off = 0; break; }
        if(h==0xffffffffu) {
            /* No extended capabilities on a present function is permitted. */
            if(off==0x100 && pci_config_read16(d->segment,d->bus,d->dev,d->func,0)!=0xffff) {off=0;break;}
            return -EINVAL;
        }
        unsigned id = h & 0xffff;
        if(id == 0x0f || id == 0x13 || id == 0x1b || id == 0x10 || id == 0x0e) {
            if(!kernel_client)return -ENOSYS;
            /* The capabilities alone change nothing. ARI only numbers the
             * functions; virtual functions would be requesters of their own. */
            unsigned delta=id==0x13?4:id==0x10?8:6;
            if(off > 0xffeU - delta) return -EINVAL;
            if(id==0x10) {
                if(pci_config_read16(d->segment,d->bus,d->dev,d->func,off+delta)&1) return -ENOSYS;
            } else if(id!=0x0e) {
                int on=ats_off(d,off+delta,id==0x0f?0x8000U:1U,id);
                if(on) return on;
            }
        }
        unsigned next = h >> 20;
        if(next && next <= off) return -EINVAL;
        off = next;
    }
    if(off) return -EINVAL;
    iommu_group_info_t group;
    int err = iommu_pci_group(d->segment,d->bus,d->dev,d->func,&group);
    /* DMA of the kernel is per requester, not a claim of isolation from PCI
     * peers. Userspace/device assignment still requires singleton ACS groups. */
    unsigned allowed=kernel_client?IOMMU_GROUP_TRUSTED:
        IOMMU_GROUP_LEGACY_PCI|(iommu_reserved_requested()?IOMMU_GROUP_RESERVED:0u);
    if(err){
        printk(KERN_INFO "iommu: %04x:%02x:%02x.%x group lookup failed err=%d\n",d->segment,d->bus,d->dev,d->func,err);
        return err;
    }
    unsigned flags=kernel_client?group.member_flags:group.flags;
    if((!kernel_client && group.members!=1) || (flags & ~allowed)){
        if(kernel_client)printk(KERN_INFO "iommu: kernel DMA group=%u members=%u blocked flags=0x%x allowed=0x%x\n",
            group.id,group.members,flags,allowed);
        return -ENOSYS;
    }
    iommu_route_t r = group.route;
    if(!iommu_translation_unit_available(r.unit) || r.requester != r.alias ||
       (!kernel_client && r.firmware_flags) || r.acpi_named){
        if(kernel_client)printk(KERN_INFO "iommu: kernel DMA route blocked unit=%u rid=%04x alias=%04x policy=0x%x named=%d\n",
            r.unit,r.requester,r.alias,(unsigned)r.firmware_flags,r.acpi_named);
        return -ENOSYS;
    }
    const iommu_unit_t *u = iommu_unit_get(r.unit);
    if(!u || (u->kind == IOMMU_AMD && u->requester == r.requester))
        return -ENOSYS;
    /* Refuse ambiguous enumerated requesters/aliases on this segment. */
    for(int i = 0; i < pci_count(); i++) {
        pci_dev_t *p = pci_get(i);
        if(p == d || p->segment != d->segment || p->header_type) continue;
        if(!kernel_client && p->bus == d->bus && p->dev == d->dev) return -ENOSYS;
        iommu_route_t other;
        int route_err=iommu_pci_route(p->segment,p->bus,p->dev,p->func,&other);
        if(route_err){
            /* A non-routed host bridge cannot be an IVHD alias in a
             * successfully parsed inventory. Retain the conservative
             * policy for all endpoints and all ambiguous parse errors. */
            if(kernel_client && route_err==-ENOENT &&
               ((p->class_code==CLASS_BRIDGE && p->subclass==0) ||
                (p->class_code==8 && p->subclass==6)))continue;
            /* A valid IVRS with no match for a different requester cannot
             * declare an alias from that requester to this one. This is
             * sufficient for trusted kernel DMA, not peer isolation.
             * Preserve the full conservative policy for user drivers. */
            if(kernel_client && u->kind==IOMMU_AMD && route_err==-ENOENT &&
               !iommu_dma_strict()) {
                printk(KERN_DEBUG "iommu: unscoped peer %04x:%02x:%02x.%x does not block kernel requester %04x\n",
                    p->segment,p->bus,p->dev,p->func,(unsigned)r.requester);
                continue;
            }
            if(kernel_client)printk(KERN_INFO "iommu: kernel DMA attach blocked by peer %04x:%02x:%02x.%x route=%d\n",
                p->segment,p->bus,p->dev,p->func,route_err);
            return -ENOSYS;
        }
        if(other.unit == r.unit && (other.requester == r.requester || other.alias == r.requester))
            return -ENOSYS;
    }
    if(pci_stop_dma_checked(d)){
        if(kernel_client)printk(KERN_WARNING "iommu: kernel PCI DMA quiesce failed\n");
        return -EIO;
    }
    iommu_domain_t *domain = iommu_domain_create(u->kind);
    if(!domain) return -ENOMEM;
    err = kernel_client ? iommu_domain_bind_trusted(domain, &r) : iommu_domain_bind(domain, &r);
    if(err && kernel_client)printk(KERN_WARNING "iommu: kernel DMA domain bind failed err=%d\n",err);
    if(err && iommu_domain_healthy(domain)) iommu_domain_destroy(domain);
    else *out = domain; /* on uncertain attach the caller must not release PCI ownership */
    return err;
}

int pci_iommu_attach(pci_dev_t *d,iommu_domain_t **out) {
    return pci_iommu_attach_mode(d,out,0);
}
int pci_iommu_attach_kernel_gpu(pci_dev_t *d,iommu_domain_t **out) {
    if(!out)return -EINVAL;
    *out=NULL;
    if(!d || d->vendor!=0x1002 || d->class_code!=3 || !d->driver ||
       strcmp(d->driver,"amdgpu"))return -EPERM;
    return pci_iommu_attach_mode(d,out,1);
}

int pci_dma_prepare(pci_dev_t *d) {
    if(!d) return -EINVAL;
    if(d->dma_prepared) return (iommu_dma_strict() && !d->dma_domain) ||
        (d->dma_domain && !iommu_domain_healthy(d->dma_domain)) ? -EIO : 0;
    if(pci_stop_dma_checked(d)) {
        d->driver="dma-quarantine";
        return -EIO;
    }
    int err=d->dma_refused?0:pci_iommu_attach_mode(d,&d->dma_domain,1);
    if(iommu_dma_strict() && !d->dma_domain && !err)err=-ENOSYS;
    /* Without a published domain direct DMA still works, whatever the reason */
    if(err && (iommu_dma_strict() || d->dma_domain)) {
        d->driver="dma-quarantine";
        return err;
    }
    d->dma_prepared=1;
    if(!d->dma_domain)printk(KERN_WARNING "iommu: %04x:%02x:%02x.%x direct DMA reason=%s err=%d\n",
        d->segment,d->bus,d->dev,d->func,d->dma_refused?"didn't start with translation":!iommu_translation_requested()?"disabled by policy":
        !iommu_translation_available()?"no usable remapper":"requester rejected",err);
    printk(KERN_INFO "pci: %04x:%02x:%02x.%x DMA backend=%s\n",
           d->segment,d->bus,d->dev,d->func,d->dma_domain?"IOMMU":"direct");
    return 0;
}
/* After a probe that failed with translated DMA: the device is stopped and
 * returned to direct DMA, so that the driver can try once more. A disk that
 * the firmware tables describe wrongly must not stop the system from starting.
 * The old domain and its pages are never used again. */
int pci_dma_fall_back(pci_dev_t *d) {
    if(!d || !d->dma_domain || d->dma_refused || iommu_dma_strict()) return -EPERM;
    if(pci_stop_dma_checked(d)) return -EIO;
    pci_irq_detach_all(d);
    iommu_poll_events(); /* what the unit refused goes to the log first */
    int err=iommu_domain_abandon(d->dma_domain);
    if(err) return err;
    printk(KERN_WARNING "iommu: %04x:%02x:%02x.%x doesn't work with translated DMA, trying direct DMA\n",
        d->segment,d->bus,d->dev,d->func);
    d->dma_domain=NULL;
    d->dma_prepared=0;
    d->dma_refused=1;
    d->driver=NULL;
    return 0;
}
void *pci_dma_alloc(pci_dev_t *d,size_t size,uint64_t mask,uint64_t *bus) {
    if(!d || !d->dma_prepared || (iommu_dma_strict() && !d->dma_domain)) return NULL;
    return dma_alloc_coherent_domain(d->dma_domain,size,mask,bus);
}
int pci_dma_free(pci_dev_t *d,void *cpu,size_t size,uint64_t bus) {
    if(!d || !d->dma_prepared) return -EINVAL;
    return dma_free_coherent_domain(d->dma_domain,cpu,size,bus);
}

static int bus_domain_open(void *node, iommu_domain_t **out) {
    pci_dev_t *d=node;
    int err=pci_iommu_attach(d,out);
    if(err==-ENOSYS && !*out && !iommu_dma_strict())err=0;
    if(!err && iommu_dma_strict() && !*out)err=-ENOSYS;
    d->dma_domain=*out;
    d->dma_prepared=!err;
    return err;
}

static int bus_reset(void *node) {
    if(!pci_can_reset(node))
        return -ENOSYS;
    return pci_reset_function(node) < 0 ? -EIO : 0;
}

static int bus_irq_attach(void *node, uint32_t index, uint8_t vector) {
    return pci_irq_attach(node, (int) index, vector) < 0 ? -EIO : 0;
}

static void bus_irq_detach(void *node, uint8_t vector) {
    pci_irq_detach(node, vector);
}

static int config_range(pci_dev_t *d, uint32_t off, uint32_t width) {
    return (width == 1 || width == 2 || width == 4) && off % width == 0 && off < (d->ecam ? 4096u : 256u);
}

static int64_t bus_config_read(void *node, uint32_t off, uint32_t width) {
    pci_dev_t *d = node;
    if(!config_range(d, off, width))
        return -EINVAL;
    uint32_t v = pci_config_read32(d->segment, d->bus, d->dev, d->func, off & ~3u) >> ((off & 3) * 8);
    return width < 4 ? v & ((1u << (width * 8)) - 1) : v;
}

// [off, off + width) touches [start, start + len)
static int touches(uint32_t off, uint32_t width, uint32_t start, uint32_t len) {
    return start && off < start + len && start < off + width;
}

static int bus_config_write(void *node, uint32_t off, uint32_t width, uint32_t value) {
    pci_dev_t *d = node;
    if(!config_range(d, off, width))
        return -EINVAL;
    if(off < 0x40 || touches(off, width, pci_find_cap(d, 0x05), 24) || touches(off, width, pci_find_cap(d, 0x11), 12))
        return -EPERM;
    if(width == 1)
        pci_config_write8(d->segment, d->bus, d->dev, d->func, off, value);
    else if(width == 2)
        pci_config_write16(d->segment, d->bus, d->dev, d->func, off, value);
    else
        pci_config_write32(d->segment, d->bus, d->dev, d->func, off, value);
    return 0;
}

const hw_bus_t pci_hw_bus = {
    .type = MX_BUS_PCI,
    .get = bus_get,
    .info = bus_info,
    .resource = bus_resource,
    .open = bus_open,
    .release = bus_release,
    .set_dma = bus_set_dma,
    .domain_open = bus_domain_open,
    .reset = bus_reset,
    .irq_attach = bus_irq_attach,
    .irq_detach = bus_irq_detach,
    .config_read = bus_config_read,
    .config_write = bus_config_write,
};
