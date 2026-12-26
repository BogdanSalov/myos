/*
 * PCI devices for drivers in user space (kernel/include/shared/device.h).
 *
 * A pci_object_t is one function of a device, taken with pci_open like a kernel
 * driver takes it with probe (pci_dev_t.driver). Life:
 *   - open: the first handle. The device answers to memory and port accesses;
 *     bus mastering is off until pci_set_master;
 *   - closed: the last handle went (on_zero_handles, also when the driver was
 *     killed). In this order: interrupts off, DMA off and waited for, then the
 *     pages pinned by a driver that didn't unpin them are freed. It stays closed;
 *   - destroyed: nothing refers to it any more, mappings of its registers
 *     included (the VMOs of pci_get_bar hold it). Now it can be opened again.
 * What the calls change in the configuration space is what belongs to the device
 * alone: the header (BARs, decoding) and the MSI registers are the kernel's.
 */

#include <drivers/pci_object.h>
#include <drivers/io.h>
#include <proc/handle.h>
#include <proc/hobjects.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <proc/spinlock.h>
#include <proc/subject.h>
#include <mm/kheap.h>
#include <mm/mm.h>
#include <mm/uaccess.h>
#include <fs/vfs.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <kmsg.h>

#define PAGE_LOW        ((uint64_t) PAGE_SIZE - 1)
#define CLASS_BRIDGE    0x06

typedef struct dma_pin {
    kobject_t obj;
    pci_object_t *dev;              // referenced
    vfile_t *pages;                 // holds the VMO's pages; NULL: released (dev->lock)
    uint64_t offset, len;
    struct dma_pin *next;           // in dev->orphans, which has a reference
} dma_pin_t;

static const char user_driver[] = "user";
static mutex_t open_lock = MUTEX_INIT;      // who takes a device (pci_dev_t.driver)

// The device doesn't use them any more (whoever comes first frees them)
static void release_pages(dma_pin_t *p) {
    mutex_lock(&p->dev->lock);
    vfile_t *pages = p->pages;
    p->pages = NULL;
    mutex_unlock(&p->dev->lock);
    if(pages)
        vfs_close(pages);
}

/* ---- The device object ---- */

static void pci_object_destroy(kobject_t *o) {
    pci_object_t *dev = (pci_object_t *) o;
    __atomic_store_n(&dev->d->driver, NULL, __ATOMIC_RELEASE);
    kfree(dev);
}

static void pci_object_closed(kobject_t *o) {
    pci_object_t *dev = (pci_object_t *) o;
    mutex_lock(&dev->lock);
    dev->closed = 1;
    interrupts_close(dev);
    pci_stop_dma(dev->d);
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

static void pci_object_describe(kobject_t *o, kobj_desc_t *d) {
    pci_dev_t *p = ((pci_object_t *) o)->d;
    snprintf(d->info, sizeof(d->info), "%02x:%02x.%x %04x:%04x%s", p->bus, p->dev, p->func, p->vendor, p->device,
             ((pci_object_t *) o)->closed ? " closed" : "");
}

static const kobject_ops_t pci_object_ops = {
    .name = "pci",
    .destroy = pci_object_destroy,
    .on_zero_handles = pci_object_closed,
    .describe = pci_object_describe,
};

static int get_dev(uint64_t h, uint32_t need, pci_object_t **dev) {
    kobject_t *o;
    int r = handle_get(get_cur_proc(), (int) h, H_TYPE_PCI, need, &o, NULL);
    if(r == 0)
        *dev = (pci_object_t *) o;
    return r;
}

static void fill_info(pci_dev_t *d, h_pci_info_t *i) {
    memset(i, 0, sizeof(*i));
    i->segment = d->segment;
    i->bus = d->bus;
    i->dev = d->dev;
    i->func = d->func;
    i->header_type = d->header_type;
    i->vendor = d->vendor;
    i->device = d->device;
    i->subsys_vendor = d->subsys_vendor;
    i->subsys_id = d->subsys_id;
    i->class_code = d->class_code;
    i->subclass = d->subclass;
    i->progif = d->progif;
    i->revision = d->revision;
    const char *driver = __atomic_load_n(&d->driver, __ATOMIC_ACQUIRE);     // a constant string
    if(driver) {
        i->flags |= H_PCI_TAKEN;
        snprintf(i->driver, sizeof(i->driver), "%s", driver);
    }
    if(d->ecam)
        i->flags |= H_PCI_EXPRESS;
    if(pci_can_reset(d))
        i->flags |= H_PCI_CAN_RESET;
    i->interrupts = pci_irq_count(d);
    for(int b = 0; b < 6; b++) {
        if(d->bar[b].type == PCI_BAR_NONE || d->bar[b].addr == 0 || d->bar[b].size == 0)
            continue;
        i->bar[b].addr = d->bar[b].addr;
        i->bar[b].size = d->bar[b].size;
        i->bar[b].type = d->bar[b].type == PCI_BAR_IO ? H_PCI_BAR_IO : H_PCI_BAR_MEM;
        i->bar[b].flags = d->bar[b].prefetch ? H_PCI_BAR_PREFETCH : 0;
    }
}

static uint64_t give_info(pci_dev_t *d, uint64_t out) {
    h_pci_info_t info;
    fill_info(d, &info);
    return (uint64_t) (int64_t) copy_to_user((void *) out, &info, sizeof(info));
}

uint64_t sys_pci_enum(uint64_t index, uint64_t info) {
    pci_dev_t *d = index < PCI_MAX_DEVICES ? pci_get((int) index) : NULL;
    return d ? give_info(d, info) : (uint64_t) -ENOENT;
}

uint64_t sys_pci_info(uint64_t h, uint64_t info) {
    pci_object_t *dev;
    int r = get_dev(h, H_RIGHT_READ, &dev);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    uint64_t ret = give_info(dev->d, info);
    kobj_put(&dev->obj);
    return ret;
}

uint64_t sys_pci_open(uint64_t index, uint64_t flags) {
    if(flags)
        return (uint64_t) -EINVAL;
    if(!subject_privileged(H_SUBJECT_PRIV_DEVICE))
        return (uint64_t) -EPERM;
    pci_dev_t *d = index < PCI_MAX_DEVICES ? pci_get((int) index) : NULL;
    if(d == NULL)
        return (uint64_t) -ENOENT;
    // Bridges stay the kernel's: other devices are behind them
    if(d->header_type != 0 || d->class_code == CLASS_BRIDGE)
        return (uint64_t) -EPERM;
    pci_object_t *dev = kmalloc(sizeof(*dev));
    if(dev == NULL)
        return (uint64_t) -ENOMEM;
    memset(dev, 0, sizeof(*dev));
    static const mutex_t unlocked = MUTEX_INIT;
    dev->lock = unlocked;
    dev->d = d;
    mutex_lock(&open_lock);
    int busy = d->driver != NULL;
    if(!busy)
        d->driver = user_driver;
    mutex_unlock(&open_lock);
    if(busy) {
        kfree(dev);
        return (uint64_t) -EBUSY;
    }
    pci_disable_busmaster(d);
    uint16_t decode = 0;
    for(int i = 0; i < 6; i++)
        if(d->bar[i].type != PCI_BAR_NONE && d->bar[i].addr)
            decode |= d->bar[i].type == PCI_BAR_IO ? 1 : 2;
    pci_config_write16(d->segment, d->bus, d->dev, d->func, 0x04,
                       pci_config_read16(d->segment, d->bus, d->dev, d->func, 0x04) | decode);
    kobj_init(&dev->obj, H_TYPE_PCI, &pci_object_ops, 0);
    int h = handle_create(get_cur_proc(), &dev->obj, H_RIGHTS_PCI);
    kobj_put(&dev->obj);
    return (uint64_t) (int64_t) h;
}

/* ---- Configuration space ---- */

static int config_range(pci_dev_t *d, uint64_t off, uint64_t width) {
    return (width == 1 || width == 2 || width == 4) && off % width == 0 && off < (d->ecam ? 4096u : 256u);
}

uint64_t sys_pci_config_read(uint64_t h, uint64_t off, uint64_t width) {
    pci_object_t *dev;
    int r = get_dev(h, H_RIGHT_READ, &dev);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    pci_dev_t *d = dev->d;
    uint64_t v = (uint64_t) -EINVAL;
    if(config_range(d, off, width)) {
        v = pci_config_read32(d->segment, d->bus, d->dev, d->func, off & ~3u) >> ((off & 3) * 8);
        if(width < 4)
            v &= (1u << (width * 8)) - 1;
    }
    kobj_put(&dev->obj);
    return v;
}

// [off, off + width) touches [start, start + len)
static int touches(uint64_t off, uint64_t width, uint64_t start, uint64_t len) {
    return start && off < start + len && start < off + width;
}

uint64_t sys_pci_config_write(uint64_t h, uint64_t off, uint64_t width, uint64_t value) {
    pci_object_t *dev;
    int r = get_dev(h, H_RIGHT_WRITE, &dev);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    pci_dev_t *d = dev->d;
    mutex_lock(&dev->lock);
    if(!config_range(d, off, width))
        r = -EINVAL;
    else if(off < 0x40 || touches(off, width, pci_find_cap(d, 0x05), 24) ||
            touches(off, width, pci_find_cap(d, 0x11), 12))
        r = -EPERM;
    else if(dev->closed)
        r = -ENODEV;
    else if(width == 1)
        pci_config_write8(d->segment, d->bus, d->dev, d->func, off, value);
    else if(width == 2)
        pci_config_write16(d->segment, d->bus, d->dev, d->func, off, value);
    else
        pci_config_write32(d->segment, d->bus, d->dev, d->func, off, value);
    mutex_unlock(&dev->lock);
    kobj_put(&dev->obj);
    return (uint64_t) (int64_t) r;
}

uint64_t sys_pci_set_master(uint64_t h, uint64_t on) {
    pci_object_t *dev;
    int r = get_dev(h, H_RIGHT_WRITE, &dev);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    mutex_lock(&dev->lock);
    if(dev->closed)
        r = -ENODEV;
    else if(!on)
        pci_stop_dma(dev->d);
    else if(pci_enable_busmaster(dev->d) < 0)
        r = -EIO;
    mutex_unlock(&dev->lock);
    kobj_put(&dev->obj);
    return (uint64_t) (int64_t) r;
}

uint64_t sys_pci_reset(uint64_t h) {
    pci_object_t *dev;
    int r = get_dev(h, H_RIGHT_WRITE, &dev);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    mutex_lock(&dev->lock);
    if(dev->closed)
        r = -ENODEV;
    else if(!pci_can_reset(dev->d))
        r = -ENOSYS;
    else if(dev->interrupts)
        r = -EBUSY;         // the reset turns MSI off behind their back
    else if(pci_reset_function(dev->d) < 0)
        r = -EIO;
    mutex_unlock(&dev->lock);
    kobj_put(&dev->obj);
    return (uint64_t) (int64_t) r;
}

/* ---- Registers ---- */

uint64_t sys_pci_get_bar(uint64_t h, uint64_t bar, uint64_t flags) {
    if(bar >= 6 || (flags & ~(uint64_t) H_PCI_BAR_WC))
        return (uint64_t) -EINVAL;
    pci_object_t *dev;
    int r = get_dev(h, H_RIGHT_MAP | H_RIGHT_READ | H_RIGHT_WRITE, &dev);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    pci_bar_t *b = &dev->d->bar[bar];
    int64_t ret;
    if((b->type != PCI_BAR_MEM32 && b->type != PCI_BAR_MEM64) || b->addr == 0 || b->size == 0) {
        ret = -ENOENT;
    } else {
        // Whole pages: a small BAR may start inside one (the info has its address)
        uint64_t start = b->addr & ~PAGE_LOW;
        uint64_t end = (b->addr + b->size + PAGE_LOW) & ~PAGE_LOW;
        ret = vmo_new_device(start, end - start, (flags & H_PCI_BAR_WC) != 0, &dev->obj,
                             H_RIGHT_READ | H_RIGHT_WRITE | H_RIGHT_MAP | H_RIGHT_DUPLICATE | H_RIGHT_TRANSFER);
    }
    kobj_put(&dev->obj);
    return (uint64_t) ret;
}

// The port of an access to an I/O BAR, or -errno
static int64_t io_port(pci_object_t *dev, uint64_t bar, uint64_t off, uint64_t width) {
    if(bar >= 6 || (width != 1 && width != 2 && width != 4) || off % width)
        return -EINVAL;
    pci_bar_t *b = &dev->d->bar[bar];
    if(b->type != PCI_BAR_IO || b->addr == 0)
        return -ENOENT;
    if(off >= b->size || width > b->size - off || b->addr + b->size > 0x10000)
        return -EINVAL;
    return (int64_t) (b->addr + off);
}

uint64_t sys_pci_io_read(uint64_t h, uint64_t bar, uint64_t off, uint64_t width) {
    pci_object_t *dev;
    int64_t r = get_dev(h, H_RIGHT_READ, &dev);
    if(r < 0)
        return (uint64_t) r;
    if((r = io_port(dev, bar, off, width)) >= 0)
        r = width == 1 ? (uint8_t) inportb(r) : width == 2 ? (uint16_t) inportw(r) : (uint32_t) inportl(r);
    kobj_put(&dev->obj);
    return (uint64_t) r;
}

uint64_t sys_pci_io_write(uint64_t h, uint64_t bar, uint64_t off, uint64_t width, uint64_t value) {
    pci_object_t *dev;
    int64_t r = get_dev(h, H_RIGHT_WRITE, &dev);
    if(r < 0)
        return (uint64_t) r;
    if((r = io_port(dev, bar, off, width)) >= 0) {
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
    pci_object_t *dev;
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
 * The pieces of [a->offset, + a->len) of the pages f holds, into the program's
 * a->segs: a->num_segs. 0 or -errno
 */
static int find_segments(vfile_t *f, h_dma_pin_args_t *a) {
    h_dma_seg_t *out = (h_dma_seg_t *) a->segs;
    h_dma_seg_t seg = { 0, 0 };
    a->num_segs = 0;
    for(uint64_t off = a->offset; off < a->offset + a->len; off += PAGE_SIZE) {
        uint64_t phys = vmo_page(f, off / PAGE_SIZE);
        if(phys == 0)
            return -ENOMEM;
        if(phys + PAGE_LOW > a->max_addr)
            return -EFBIG;
        if(seg.len && phys == seg.addr + seg.len) {
            seg.len += PAGE_SIZE;
            continue;
        }
        if(seg.len && a->num_segs++ < a->max_segs && copy_to_user(&out[a->num_segs - 1], &seg, sizeof(seg)) < 0)
            return -EFAULT;
        seg.addr = phys;
        seg.len = PAGE_SIZE;
    }
    if(a->num_segs++ < a->max_segs && copy_to_user(&out[a->num_segs - 1], &seg, sizeof(seg)) < 0)
        return -EFAULT;
    return a->num_segs > a->max_segs ? -EMSGSIZE : 0;
}

uint64_t sys_dma_pin(uint64_t h, uint64_t uargs) {
    h_dma_pin_args_t a;
    if(copy_from_user(&a, (void *) uargs, sizeof(a)) < 0)
        return (uint64_t) -EFAULT;
    if(a.size < sizeof(a) || a.version != H_DMA_PIN_VERSION || a.options == 0 ||
       (a.options & ~(H_DMA_READ | H_DMA_WRITE)) || a.len == 0 || ((a.offset | a.len) & PAGE_LOW))
        return (uint64_t) -EINVAL;
    pci_object_t *dev;
    int r = get_dev(h, H_RIGHT_WRITE, &dev);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    uint32_t need = ((a.options & H_DMA_READ) ? H_RIGHT_READ : 0) | ((a.options & H_DMA_WRITE) ? H_RIGHT_WRITE : 0);
    kobject_t *vmo;
    vfile_t *pages = NULL;
    dma_pin_t *p = NULL;
    r = handle_get(get_cur_proc(), a.vmo, H_TYPE_VMO, need, &vmo, NULL);
    if(r == 0) {
        uint64_t size = (vmo_object_size(vmo) + PAGE_LOW) & ~PAGE_LOW;
        if(a.offset >= size || a.len > size - a.offset || (pages = vmo_hold_pages(vmo)) == NULL)
            r = -EINVAL;
        kobj_put(vmo);
    }
    if(r == 0)
        r = find_segments(pages, &a);
    if((r == 0 || r == -EMSGSIZE) && copy_to_user((void *) uargs, &a, sizeof(a)) < 0)
        r = -EFAULT;
    if(r == 0 && (p = kmalloc(sizeof(*p))) == NULL)
        r = -ENOMEM;
    if(r < 0) {
        if(pages)
            vfs_close(pages);
        kobj_put(&dev->obj);
        return (uint64_t) (int64_t) r;
    }
    memset(p, 0, sizeof(*p));
    p->dev = dev;                   // the reference is the pin's now
    p->pages = pages;
    p->offset = a.offset;
    p->len = a.len;
    kobj_init(&p->obj, H_TYPE_DMA, &dma_pin_ops, 0);
    r = handle_create(get_cur_proc(), &p->obj, H_RIGHTS_DMA);
    if(r < 0) {
        vfs_close(pages);           // the device never heard of it
        p->pages = NULL;
    }
    kobj_put(&p->obj);
    return (uint64_t) (int64_t) r;
}

uint64_t sys_dma_unpin(uint64_t h) {
    kobject_t *o;
    int r = handle_get(get_cur_proc(), (int) h, H_TYPE_DMA, H_RIGHT_WRITE, &o, NULL);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    release_pages((dma_pin_t *) o);
    handle_close(get_cur_proc(), (int) h);
    kobj_put(o);
    return 0;
}
