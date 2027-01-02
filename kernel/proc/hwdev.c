/*
 * Devices for drivers in user space (kernel/include/shared/device.h), whatever
 * bus they are on (hw_bus_t, kernel/include/proc/hwdev.h). Life of a hwdev_t:
 *   - open: the first handle. The device answers to memory and port accesses;
 *     its DMA is off until device_set_dma;
 *   - closed: the last handle went (on_zero_handles, also when the driver was
 *     killed). In this order: interrupts off, DMA off and waited for, then the
 *     pages pinned by a driver that didn't unpin them are freed. It stays closed;
 *   - destroyed: nothing refers to it any more, mappings of its registers
 *     included (the VMOs of device_get_mmio hold it). Now it can be opened again.
 */

#include <proc/hwdev.h>
#include <drivers/dma_mem.h>
#include <drivers/iommu.h>
#include <kmsg.h>
#include <proc/handle.h>
#include <proc/info.h>
#include <proc/hobjects.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <proc/subject.h>
#include <drivers/io.h>
#include <mm/kheap.h>
#include <mm/mm.h>
#include <mm/uaccess.h>
#include <fs/vfs.h>
#include <shared/string.h>
#include <shared/errno.h>

#define PAGE_LOW        ((uint64_t) PAGE_SIZE - 1)

// Where devices come from; device_open counts through them in this order
static const hw_bus_t *const buses[] = { &pci_hw_bus };

typedef struct dma_pin {
    kobject_t obj;
    hwdev_t *dev;              // referenced
    memobj_t *pages;                // the VMO's memory, pinned; NULL: released (dev->lock)
    uint64_t offset, len, iova;
    struct dma_pin *next;           // in dev->orphans, which has a reference
} dma_pin_t;

// The device doesn't use them any more (whoever comes first frees them)
static int release_pages(dma_pin_t *p) {
    hwdev_t *dev = p->dev;
    mutex_lock(&dev->lock);
    memobj_t *pages = p->pages;
    /* If shutdown failed, the device may still access even identity-mapped
     * pages. Keep the VMO pin in that case, regardless of the backend. */
    if(pages && dev->closed && !dev->dma_stopped) {
        mutex_unlock(&dev->lock);
        return -EIO;
    }
    if(pages && dev->domain) {
        // While the device works too: after the unmap it can't reach the pages any more
        if(!iommu_domain_healthy(dev->domain)) {
            if(dev->closed) iommu_domain_quarantine(dev->domain);
            mutex_unlock(&dev->lock);
            return dev->closed ? -EIO : -EBUSY;
        }
        if(iommu_domain_unmap(dev->domain, p->iova, p->len / PAGE_SIZE)) {
            iommu_domain_quarantine(dev->domain);
            mutex_unlock(&dev->lock);
            return -EIO;
        }
    }
    p->pages = NULL;
    mutex_unlock(&dev->lock);
    if(pages) vmo_unpin(pages);
    return 0;
}

/* ---- The device object ---- */

static void hwdev_destroy(kobject_t *o) {
    hwdev_t *dev = (hwdev_t *) o;
    if(!dev->dma_stopped) {
        if(dev->domain) iommu_domain_quarantine(dev->domain);
        printk(KERN_ERR "hwdev: keeping device claimed after unconfirmed DMA shutdown\n");
        kfree(dev);
        return;
    }
    if(dev->domain) {
        if(iommu_domain_unbind(dev->domain)) {
            iommu_domain_quarantine(dev->domain);
            /* Never return this requester to a new owner with stale DMA. */
            kfree(dev);
            return;
        }
        iommu_domain_destroy(dev->domain);
    }
    dev->bus->release(dev->node);
    kfree(dev);
}

static void hwdev_closed(kobject_t *o) {
    hwdev_t *dev = (hwdev_t *) o;
    mutex_lock(&dev->lock);
    dev->closed = 1;
    interrupts_close(dev);
    dev->dma_stopped = dev->bus->set_dma(dev->node, 0) == 0;
    if(!dev->dma_stopped) {
        if(dev->domain) iommu_domain_quarantine(dev->domain);
        printk(KERN_ERR "hwdev: DMA shutdown failed; retaining pins and device ownership\n");
    }
    dma_pin_t *orphans = dev->orphans;
    dev->orphans = NULL;
    mutex_unlock(&dev->lock);
    while(orphans) {
        dma_pin_t *p = orphans;
        orphans = p->next;
        release_pages(p);
        kobj_put(&p->obj);
    }
}

static void fill_info(const hw_bus_t *bus, void *node, mx_device_info_t *i) {
    memset(i, 0, sizeof(*i));
    i->bus = bus->type;
    bus->info(node, i);
    for(uint32_t r = 0; r < MX_DEVICE_RESOURCES; r++)
        bus->resource(node, r, &i->resource[r]);
}

static void hwdev_describe(kobject_t *o, kobj_desc_t *d) {
    hwdev_t *dev = (hwdev_t *) o;
    mx_device_info_t i;
    fill_info(dev->bus, dev->node, &i);
    snprintf(d->info, sizeof(d->info), "%s%s", i.name, dev->closed ? " closed" : "");
}

static const kobject_ops_t hwdev_ops = {
    .name = "device",
    .destroy = hwdev_destroy,
    .on_zero_handles = hwdev_closed,
    .describe = hwdev_describe,
};

static int get_dev(uint64_t h, uint32_t need, hwdev_t **dev) {
    kobject_t *o;
    int r = handle_get(get_cur_proc(), (int) h, H_TYPE_DEVICE, need, &o, NULL);
    *dev = r == 0 ? (hwdev_t *) o : NULL;
    return r;
}

// For a call that changes the device: with its lock, and not closed
static int lock_dev(uint64_t h, hwdev_t **dev) {
    int r = get_dev(h, H_RIGHT_WRITE, dev);
    if(r < 0)
        return r;
    mutex_lock(&(*dev)->lock);
    if(!(*dev)->closed)
        return 0;
    mutex_unlock(&(*dev)->lock);
    kobj_put(&(*dev)->obj);
    return -ENODEV;
}

static uint64_t unlock_dev(hwdev_t *dev, int64_t ret) {
    mutex_unlock(&dev->lock);
    kobj_put(&dev->obj);
    return (uint64_t) ret;
}

// Device index of all the buses
static void *find_node(uint64_t index, const hw_bus_t **bus) {
    for(uint32_t b = 0; b < sizeof(buses) / sizeof(buses[0]); b++) {
        void *node;
        for(uint32_t i = 0; (node = buses[b]->get(i)) != NULL; i++)
            if(index-- == 0) {
                *bus = buses[b];
                return node;
            }
    }
    return NULL;
}

int device_info(kobject_t *o, info_buf_t *b) {
    mx_device_info_t *i = info_next(b);
    if(i)
        fill_info(((hwdev_t *) o)->bus, ((hwdev_t *) o)->node, i);
    return 0;
}

void devices_list(info_buf_t *b) {
    const hw_bus_t *bus;
    void *node;
    while((node = find_node(b->count, &bus))) {
        mx_device_info_t *i = info_next(b);
        if(i)
            fill_info(bus, node, i);
    }
}

uint64_t sys_device_open(uint64_t index, uint64_t flags) {
    if(flags)
        return (uint64_t) -EINVAL;
    if(!subject_privileged(H_SUBJECT_PRIV_DEVICE))
        return (uint64_t) -EPERM;
    const hw_bus_t *bus;
    void *node = find_node(index, &bus);
    if(node == NULL)
        return (uint64_t) -ENOENT;
    hwdev_t *dev = kmalloc(sizeof(*dev));
    if(dev == NULL)
        return (uint64_t) -ENOMEM;
    memset(dev, 0, sizeof(*dev));
    static const mutex_t unlocked = MUTEX_INIT;
    dev->lock = unlocked;
    dev->bus = bus;
    dev->node = node;
    int r = bus->open(node);
    if(r < 0) {
        kfree(dev);
        return (uint64_t) (int64_t) r;
    }
    dev->dma_stopped = 1;
    if(bus->domain_open && (r = bus->domain_open(node, &dev->domain)) < 0) {
        if(!dev->domain) bus->release(node);
        kfree(dev);
        return (uint64_t)(int64_t)r;
    }
    kobj_init(&dev->obj, H_TYPE_DEVICE, &hwdev_ops, 0);
    r = handle_create(get_cur_proc(), &dev->obj, H_RIGHTS_DEVICE);
    kobj_put(&dev->obj);
    return (uint64_t) (int64_t) r;
}

uint64_t sys_device_set_dma(uint64_t h, uint64_t on) {
    hwdev_t *dev;
    int r = lock_dev(h, &dev);
    if(r < 0) return (uint64_t)(int64_t)r;
    if(on && dev->domain && !iommu_domain_healthy(dev->domain))
        return unlock_dev(dev, -EIO);
    r = dev->bus->set_dma(dev->node, on != 0);
    dev->dma_stopped = !on && r == 0;
    if(r && dev->domain) iommu_domain_quarantine(dev->domain);
    return unlock_dev(dev, r);
}

uint64_t sys_device_reset(uint64_t h) {
    hwdev_t *dev;
    int r = lock_dev(h, &dev);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    // A reset would turn the interrupts off behind their back
    return unlock_dev(dev, (dev->interrupts || dev->domain) ? -EBUSY : dev->bus->reset(dev->node));
}

uint64_t sys_pci_config_read(uint64_t h, uint64_t off, uint64_t width) {
    hwdev_t *dev;
    int r = get_dev(h, H_RIGHT_READ, &dev);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    int64_t v = -ENOSYS;
    if(dev->bus->config_read)
        v = off >= 4096 || width > 4 ? -EINVAL : dev->bus->config_read(dev->node, off, width);
    kobj_put(&dev->obj);
    return (uint64_t) v;
}

uint64_t sys_pci_config_write(uint64_t h, uint64_t off, uint64_t width, uint64_t value) {
    hwdev_t *dev;
    int r = lock_dev(h, &dev);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    r = -ENOSYS;
    if(dev->bus->config_write)
        r = off >= 4096 || width > 4 ? -EINVAL : dev->bus->config_write(dev->node, off, width, value);
    return unlock_dev(dev, r);
}

/* ---- Registers ---- */

static int get_resource(hwdev_t *dev, uint64_t index, uint32_t type, mx_resource_t *r) {
    if(index >= MX_DEVICE_RESOURCES)
        return -EINVAL;
    memset(r, 0, sizeof(*r));
    return dev->bus->resource(dev->node, index, r) < 0 || r->type != type ? -ENOENT : 0;
}

uint64_t sys_device_get_mmio(uint64_t h, uint64_t index, uint64_t flags) {
    if(flags & ~(uint64_t) H_MMIO_WC)
        return (uint64_t) -EINVAL;
    hwdev_t *dev;
    int64_t ret = get_dev(h, H_RIGHT_MAP | H_RIGHT_READ | H_RIGHT_WRITE, &dev);
    if(ret < 0)
        return (uint64_t) ret;
    mx_resource_t res;
    ret = get_resource(dev, index, MX_RESOURCE_MMIO, &res);
    if(ret == 0) {
        // Whole pages: a small one may start inside a page (the info has its address)
        uint64_t start = res.addr & ~PAGE_LOW;
        uint64_t end = (res.addr + res.size + PAGE_LOW) & ~PAGE_LOW;
        ret = vmo_new_device(start, end - start, (flags & H_MMIO_WC) != 0, &dev->obj,
                             H_RIGHT_READ | H_RIGHT_WRITE | H_RIGHT_MAP | H_RIGHT_DUPLICATE | H_RIGHT_TRANSFER);
    }
    kobj_put(&dev->obj);
    return (uint64_t) ret;
}

// The port of an access to an I/O resource, or -errno
static int64_t io_port(hwdev_t *dev, uint64_t index, uint64_t off, uint64_t width) {
    if((width != 1 && width != 2 && width != 4) || off % width)
        return -EINVAL;
    mx_resource_t r;
    int ret = get_resource(dev, index, MX_RESOURCE_IO, &r);
    if(ret < 0)
        return ret;
    if(off >= r.size || width > r.size - off || r.addr + r.size > 0x10000)
        return -EINVAL;
    return (int64_t) (r.addr + off);
}

uint64_t sys_device_io_read(uint64_t h, uint64_t index, uint64_t off, uint64_t width) {
    hwdev_t *dev;
    int64_t r = get_dev(h, H_RIGHT_READ, &dev);
    if(r < 0)
        return (uint64_t) r;
    if((r = io_port(dev, index, off, width)) >= 0)
        r = width == 1 ? (uint8_t) inportb(r) : width == 2 ? (uint16_t) inportw(r) : (uint32_t) inportl(r);
    kobj_put(&dev->obj);
    return (uint64_t) r;
}

uint64_t sys_device_io_write(uint64_t h, uint64_t index, uint64_t off, uint64_t width, uint64_t value) {
    hwdev_t *dev;
    int64_t r = get_dev(h, H_RIGHT_WRITE, &dev);
    if(r < 0)
        return (uint64_t) r;
    if((r = io_port(dev, index, off, width)) >= 0) {
        if(width == 1)
            outportb(r, value);
        else if(width == 2)
            outportw(r, value);
        else
            outportl(r, value);
        r = 0;
    }
    kobj_put(&dev->obj);
    return (uint64_t) r;
}

/* ---- DMA memory ---- */

uint64_t sys_vmo_create_contiguous(uint64_t h, uint64_t size, uint64_t max_addr) {
    hwdev_t *dev;
    int r = get_dev(h, H_RIGHT_WRITE, &dev);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    kobj_put(&dev->obj);
    return (uint64_t) vmo_new_contiguous(size, max_addr);
}

static void dma_pin_destroy(kobject_t *o) {
    dma_pin_t *p = (dma_pin_t *) o;
    kobj_put(&p->dev->obj);
    kfree(p);
}

/**
 * Closed without unpin: the device may still be writing there. The pages stay
 * with the device until its DMA is off (it may be off already)
 */
static void dma_pin_closed(kobject_t *o) {
    dma_pin_t *p = (dma_pin_t *) o;
    mutex_lock(&p->dev->lock);
    int wait = p->pages && !p->dev->closed;
    if(wait) {
        kobj_get(o);
        p->next = p->dev->orphans;
        p->dev->orphans = p;
    }
    mutex_unlock(&p->dev->lock);
    if(!wait)
        release_pages(p);
}

static void dma_pin_describe(kobject_t *o, kobj_desc_t *d) {
    dma_pin_t *p = (dma_pin_t *) o;
    d->peer = p->dev->obj.koid;
    snprintf(d->info, sizeof(d->info), "offset=%lu size=%lu", (unsigned long) p->offset, (unsigned long) p->len);
}

static const kobject_ops_t dma_pin_ops = {
    .name = "dma",
    .destroy = dma_pin_destroy,
    .on_zero_handles = dma_pin_closed,
    .describe = dma_pin_describe,
};

/**
 * The pieces of [a->offset, + a->len) of the pinned object o, into the program's
 * a->segs: a->num_segs. 0 or -errno
 */
static int find_segments(memobj_t *o, h_dma_pin_args_t *a) {
    h_dma_seg_t *out = (h_dma_seg_t *) a->segs;
    h_dma_seg_t seg = { 0, 0 };
    a->num_segs = 0;
    for(uint64_t off = a->offset; off < a->offset + a->len; off += PAGE_SIZE) {
        uint64_t phys = memobj_pinned_page(o, off / PAGE_SIZE);
        if(phys == 0)
            return -ENOMEM;
        dma_addr_t bus;
        int err = dma_map_direct(phys, PAGE_SIZE, a->max_addr, &bus);
        if(err)
            return err;
        if(seg.len && bus == seg.addr + seg.len) {
            seg.len += PAGE_SIZE;
            continue;
        }
        if(seg.len && a->num_segs++ < a->max_segs && copy_to_user(&out[a->num_segs - 1], &seg, sizeof(seg)) < 0)
            return -EFAULT;
        seg.addr = bus;
        seg.len = PAGE_SIZE;
    }
    if(a->num_segs++ < a->max_segs && copy_to_user(&out[a->num_segs - 1], &seg, sizeof(seg)) < 0)
        return -EFAULT;
    return a->num_segs > a->max_segs ? -EMSGSIZE : 0;
}

static int map_translated(hwdev_t *dev, memobj_t *o, h_dma_pin_args_t *a, uint64_t *iova) {
    a->num_segs = 1;
    if(!a->max_segs) return -EMSGSIZE;
    unsigned prot = ((a->options & H_DMA_READ) ? IOMMU_READ : 0) |
                    ((a->options & H_DMA_WRITE) ? IOMMU_WRITE : 0);
    size_t n = a->len / PAGE_SIZE;
    if(n > 4096) return -EFBIG; /* bounded first implementation: 16 MiB per pin */
    uint64_t *frames = kmalloc(n * sizeof(*frames));
    if(!frames) return -ENOMEM;
    for(size_t i = 0; i < n; i++)
        frames[i] = memobj_pinned_page(o, a->offset / PAGE_SIZE + i);
    int err = iommu_domain_map(dev->domain, frames, n, a->max_addr, prot, iova);
    kfree(frames);
    if(err) return err == -ENOSPC ? -EFBIG : err; /* nothing free that the device reaches */
    h_dma_seg_t seg = {.addr = *iova, .len = a->len};
    return copy_to_user((void *)a->segs, &seg, sizeof(seg)) < 0 ? -EFAULT : 0;
}

uint64_t sys_dma_pin(uint64_t h, uint64_t uargs) {
    h_dma_pin_args_t a;
    if(copy_from_user(&a, (void *) uargs, sizeof(a)) < 0)
        return (uint64_t) -EFAULT;
    if(a.size < sizeof(a) || a.version != H_DMA_PIN_VERSION || a.options == 0 ||
       (a.options & ~(H_DMA_READ | H_DMA_WRITE)) || a.len == 0 || ((a.offset | a.len) & PAGE_LOW))
        return (uint64_t) -EINVAL;
    hwdev_t *dev;
    int r = lock_dev(h, &dev);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    if(dev->domain && !iommu_domain_healthy(dev->domain))
        return unlock_dev(dev, -EIO);
    uint64_t iova = 0;
    uint32_t need = ((a.options & H_DMA_READ) ? H_RIGHT_READ : 0) | ((a.options & H_DMA_WRITE) ? H_RIGHT_WRITE : 0);
    kobject_t *vmo;
    memobj_t *pages = NULL;
    dma_pin_t *p = NULL;
    r = handle_get(get_cur_proc(), a.vmo, H_TYPE_VMO, need, &vmo, NULL);
    if(r == 0) {
        uint64_t size = (vmo_object_size(vmo) + PAGE_LOW) & ~PAGE_LOW;
        if(a.offset >= size || a.len > size - a.offset || (pages = vmo_pin(vmo)) == NULL)
            r = -EINVAL;
        kobj_put(vmo);
    }
    if(r == 0)
        r = dev->domain ? map_translated(dev, pages, &a, &iova) : find_segments(pages, &a);
    if((r == 0 || r == -EMSGSIZE) && copy_to_user((void *) uargs, &a, sizeof(a)) < 0)
        r = -EFAULT;
    if(r == 0 && (p = kmalloc(sizeof(*p))) == NULL)
        r = -ENOMEM;
    if(r < 0) {
        if(iova && iommu_domain_unmap(dev->domain, iova, a.len / PAGE_SIZE))
            iommu_domain_quarantine(dev->domain);
        if(pages && (!dev->domain || iommu_domain_healthy(dev->domain)))
            vmo_unpin(pages);
        return unlock_dev(dev, r);
    }
    memset(p, 0, sizeof(*p));
    p->dev = dev;                   // the reference is the pin's now
    p->pages = pages;
    p->offset = a.offset;
    p->len = a.len;
    p->iova = iova;
    kobj_init(&p->obj, H_TYPE_DMA, &dma_pin_ops, 0);
    r = handle_create(get_cur_proc(), &p->obj, H_RIGHTS_DMA);
    if(r < 0) (void)release_pages(p);
    mutex_unlock(&dev->lock); /* pin owns get_dev's reference */
    kobj_put(&p->obj);
    return (uint64_t) (int64_t) r;
}

uint64_t sys_dma_unpin(uint64_t h) {
    kobject_t *o;
    int r = handle_get(get_cur_proc(), (int) h, H_TYPE_DMA, H_RIGHT_WRITE, &o, NULL);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    r = release_pages((dma_pin_t *) o);
    if(!r) handle_close(get_cur_proc(), (int) h);
    kobj_put(o);
    return (uint64_t)(int64_t)r;
}
