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
#include <proc/handle.h>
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

// Where devices come from; device_enum counts through them in this order
static const hw_bus_t *const buses[] = { &pci_hw_bus };

typedef struct dma_pin {
    kobject_t obj;
    hwdev_t *dev;              // referenced
    memobj_t *pages;                // the VMO's memory, pinned; NULL: released (dev->lock)
    uint64_t offset, len;
    struct dma_pin *next;           // in dev->orphans, which has a reference
} dma_pin_t;

// The device doesn't use them any more (whoever comes first frees them)
static void release_pages(dma_pin_t *p) {
    mutex_lock(&p->dev->lock);
    memobj_t *pages = p->pages;
    p->pages = NULL;
    mutex_unlock(&p->dev->lock);
    if(pages)
        vmo_unpin(pages);
}

/* ---- The device object ---- */

static void hwdev_destroy(kobject_t *o) {
    hwdev_t *dev = (hwdev_t *) o;
    dev->bus->release(dev->node);
    kfree(dev);
}

static void hwdev_closed(kobject_t *o) {
    hwdev_t *dev = (hwdev_t *) o;
    mutex_lock(&dev->lock);
    dev->closed = 1;
    interrupts_close(dev);
    dev->bus->set_dma(dev->node, 0);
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

static void fill_info(const hw_bus_t *bus, void *node, h_device_info_t *i) {
    memset(i, 0, sizeof(*i));
    i->bus = bus->type;
    bus->info(node, i);
    for(uint32_t r = 0; r < H_DEVICE_RESOURCES; r++)
        bus->resource(node, r, &i->resource[r]);
}

static void hwdev_describe(kobject_t *o, kobj_desc_t *d) {
    hwdev_t *dev = (hwdev_t *) o;
    h_device_info_t i;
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

static uint64_t give_info(const hw_bus_t *bus, void *node, uint64_t out) {
    h_device_info_t info;
    fill_info(bus, node, &info);
    return (uint64_t) (int64_t) copy_to_user((void *) out, &info, sizeof(info));
}

uint64_t sys_device_enum(uint64_t index, uint64_t info) {
    const hw_bus_t *bus;
    void *node = find_node(index, &bus);
    return node ? give_info(bus, node, info) : (uint64_t) -ENOENT;
}

uint64_t sys_device_info(uint64_t h, uint64_t info) {
    hwdev_t *dev;
    int r = get_dev(h, H_RIGHT_READ, &dev);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    uint64_t ret = give_info(dev->bus, dev->node, info);
    kobj_put(&dev->obj);
    return ret;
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
    kobj_init(&dev->obj, H_TYPE_DEVICE, &hwdev_ops, 0);
    r = handle_create(get_cur_proc(), &dev->obj, H_RIGHTS_DEVICE);
    kobj_put(&dev->obj);
    return (uint64_t) (int64_t) r;
}

uint64_t sys_device_set_dma(uint64_t h, uint64_t on) {
    hwdev_t *dev;
    int r = lock_dev(h, &dev);
    return r < 0 ? (uint64_t) (int64_t) r : unlock_dev(dev, dev->bus->set_dma(dev->node, on != 0));
}

uint64_t sys_device_reset(uint64_t h) {
    hwdev_t *dev;
    int r = lock_dev(h, &dev);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    // A reset would turn the interrupts off behind their back
    return unlock_dev(dev, dev->interrupts ? -EBUSY : dev->bus->reset(dev->node));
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

static int get_resource(hwdev_t *dev, uint64_t index, uint32_t type, h_resource_t *r) {
    if(index >= H_DEVICE_RESOURCES)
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
    h_resource_t res;
    ret = get_resource(dev, index, H_RESOURCE_MMIO, &res);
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
    h_resource_t r;
    int ret = get_resource(dev, index, H_RESOURCE_IO, &r);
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
    hwdev_t *dev;
    int r = get_dev(h, H_RIGHT_WRITE, &dev);
    if(r < 0)
        return (uint64_t) (int64_t) r;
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
        r = find_segments(pages, &a);
    if((r == 0 || r == -EMSGSIZE) && copy_to_user((void *) uargs, &a, sizeof(a)) < 0)
        r = -EFAULT;
    if(r == 0 && (p = kmalloc(sizeof(*p))) == NULL)
        r = -ENOMEM;
    if(r < 0) {
        if(pages)
            vmo_unpin(pages);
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
        vmo_unpin(pages);           // the device never heard of it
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
