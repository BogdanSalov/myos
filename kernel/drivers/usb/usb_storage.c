/*
 * USB mass storage: flash drives and card readers (interface class 08,
 * subclass 06 = SCSI transparent, protocol 50 = Bulk-Only Transport)
 *
 *  - every command: CBW (31 bytes, bulk OUT), the data (bulk IN or OUT),
 *    CSW (13 bytes, bulk IN). A stalled data stage: the endpoint's halt is
 *    cleared and the CSW read; a bad CSW or a phase error: reset recovery
 *    (Bulk-Only Mass Storage Reset + clear halt of both endpoints)
 *  - SCSI: INQUIRY, TEST UNIT READY, REQUEST SENSE, READ CAPACITY(10),
 *    READ(10), WRITE(10); LUN 0 only, 512 byte blocks only, up to 2 TB
 *  - each drive is a block device usb0, usb1... (/dev/usb0, /mnt/usb0): found
 *    at boot it is mounted like the other disks (root=usb0 works too); plugged
 *    in later it's mounted on /mnt/usbN at once; pulled out, its I/O fails and
 *    it is unmounted if nothing uses it (then the name is free again)
 *  - data goes through a 64 KB bounce buffer (contiguous, for the controller)
 */

#include <arch/x86_64/percpu.h>
#include <drivers/usb.h>
#include <drivers/device.h>
#include <drivers/block.h>
#include <arch/x86_64/clock.h>
#include <proc/props.h>
#include <proc/waitq.h>
#include <proc/sched.h>
#include <mm/memory.h>
#include <fs/vfs.h>
#include <fs/ext4_vfs.h>
#include <mm/mm.h>
#include <mm/paging.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <kmsg.h>

#define MAX_DISKS   (MAX_DEVICES - DEV_ID_USB)
#define BUF_PAGES   16          // 64 KB
#define MULTI_MAX   128         // sectors of one request

#define CBW_SIG     0x43425355
#define CSW_SIG     0x53425355

#define SCSI_TEST_UNIT_READY    0x00
#define SCSI_REQUEST_SENSE      0x03
#define SCSI_INQUIRY            0x12
#define SCSI_READ_CAPACITY10    0x25
#define SCSI_READ10             0x28
#define SCSI_WRITE10            0x2A
#define SCSI_SYNC_CACHE10       0x35

#define SENSE_NOT_READY         2
#define SENSE_ILLEGAL_REQUEST   5
#define SENSE_UNIT_ATTENTION    6

typedef struct {
    usb_device_t *udev;         // NULL: never used
    usb_hcd_t *dma_hcd;         // retained buffers belong to this controller
    usb_endpoint_t *in, *out;
    uint8_t iface;
    uint8_t max_lun;
    uint32_t tag;
    uint8_t *buf;               // data (64 KB)
    uint64_t buf_phys;
    uint8_t *cmd;               // CBW at 0, CSW at 512
    uint64_t cmd_phys;
    uint32_t block_size;
    uint64_t blocks;
    uint8_t sense_key, asc, ascq;
    char vendor[9], product[17];
    char usbname[16];           // the USB device ("1-3")
    int registered;             // a block device (devs[i])
    int no_flush;               // refused SYNCHRONIZE CACHE
    char sector[512];           // iobuf of the block layer
    volatile int gone;
    uint64_t errors, resets;
} disk_t;

static disk_t disks[MAX_DISKS];
static device_t devs[MAX_DISKS];

static void put32(uint8_t *p, uint32_t v) {
    p[0] = v;
    p[1] = v >> 8;
    p[2] = v >> 16;
    p[3] = v >> 24;
}

static uint32_t get32(const uint8_t *p) {
    return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t) p[3] << 24);
}

static uint32_t get32be(const uint8_t *p) {
    return ((uint32_t) p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
}

static void wait_ms(uint32_t ms) {
    if(get_cur_thread() && preemptible())
        sleep_ms(ms);
    else
        mdelay(ms);
}

/**
 * Reset recovery (Bulk-Only Transport 5.3.4)
 */
static void reset_recovery(disk_t *k) {
    usb_device_t *d = k->udev;
    if(d->gone)
        return;
    k->resets++;
    usb_control(d, USB_DIR_OUT | USB_TYPE_CLASS | USB_RECIP_INTERFACE, 0xFF, 0, k->iface, NULL, 0);
    usb_clear_halt(d, k->in);
    usb_clear_halt(d, k->out);
}

/**
 * One command: 0 done (*got: data bytes), 1 failed (CSW status 1: ask for the
 * sense), < 0 transport error
 */
static int bot(disk_t *k, const uint8_t *cb, int cblen, int in, uint32_t len, uint32_t *got) {
    usb_device_t *d = k->udev;
    if(k->gone || d->gone)
        return -ENODEV;
    uint8_t *cbw = k->cmd;
    memset(cbw, 0, 31);
    uint32_t tag = ++k->tag;
    put32(cbw, CBW_SIG);
    put32(cbw + 4, tag);
    put32(cbw + 8, len);
    cbw[12] = in ? 0x80 : 0;
    cbw[13] = 0;                // LUN
    cbw[14] = cblen;
    memcpy(cbw + 15, cb, cblen);
    int r = d->hcd->ops->bulk(d, k->out, k->cmd_phys, 31);
    if(r != 31) {
        if(r != -ENODEV)
            reset_recovery(k);
        return r == -ENODEV ? r : -EIO;
    }
    uint32_t data = 0;
    if(len) {
        usb_endpoint_t *ep = in ? k->in : k->out;
        r = d->hcd->ops->bulk(d, ep, k->buf_phys, len);
        if(r == -EPIPE) {
            usb_clear_halt(d, ep);      // the CSW still comes
        } else if(r < 0) {
            if(r != -ENODEV)
                reset_recovery(k);
            return r == -ENODEV ? r : -EIO;
        } else {
            data = r;
        }
    }
    uint8_t *csw = k->cmd + 512;
    memset(csw, 0, 13);
    r = d->hcd->ops->bulk(d, k->in, k->cmd_phys + 512, 13);
    if(r == -EPIPE) {
        usb_clear_halt(d, k->in);
        r = d->hcd->ops->bulk(d, k->in, k->cmd_phys + 512, 13);
    }
    if(r == -ENODEV)
        return r;
    if(r != 13 || get32(csw) != CSW_SIG || get32(csw + 4) != tag || csw[12] > 1) {
        reset_recovery(k);
        return -EIO;
    }
    if(got)
        *got = data;
    return csw[12] == 0 ? 0 : 1;
}

static void request_sense(disk_t *k) {
    uint8_t cb[6] = {SCSI_REQUEST_SENSE, 0, 0, 0, 18, 0};
    k->sense_key = k->asc = k->ascq = 0;
    uint32_t got = 0;
    if(bot(k, cb, 6, 1, 18, &got) == 0 && got >= 14) {
        k->sense_key = k->buf[2] & 0xF;
        k->asc = k->buf[12];
        k->ascq = k->buf[13];
    }
}

/**
 * A SCSI command: 0 done, -EIO failed (k->sense_* set), other < 0 transport.
 * A UNIT ATTENTION (medium changed, reset) is retried once
 */
static int scsi(disk_t *k, const uint8_t *cb, int cblen, int in, uint32_t len, uint32_t *got) {
    for(int attempt = 0; attempt < 2; attempt++) {
        int r = bot(k, cb, cblen, in, len, got);
        if(r <= 0)
            return r;
        request_sense(k);
        if(k->sense_key != SENSE_UNIT_ATTENTION)
            break;
    }
    return -EIO;
}

static int rw10(disk_t *k, int write, uint32_t lba, uint32_t count) {
    uint8_t cb[10] = {write ? SCSI_WRITE10 : SCSI_READ10, 0, lba >> 24, lba >> 16, lba >> 8, lba, 0,
                      count >> 8, count, 0};
    uint32_t len = count * 512;
    for(int attempt = 0; attempt < 3; attempt++) {
        uint32_t got = 0;
        int r = scsi(k, cb, 10, !write, len, &got);
        if(r == 0 && got == len)
            return 0;
        k->errors++;
        if(r == -ENODEV)
            return r;
        printk(KERN_WARNING "usb-storage: %s: %s of %u sectors at %u failed (%d, sense %x/%02x/%02x)\n",
               devs[k - disks].mount, write ? "write" : "read", count, lba, r, k->sense_key, k->asc, k->ascq);
    }
    return -EIO;
}

/* ------------------------------------------------------------------------- */
/* Block device                                                              */
/* ------------------------------------------------------------------------- */

static char *usbd_read(device_t *dev, uint32_t lba) {
    disk_t *k = dev->priv;
    if(lba >= k->blocks || rw10(k, 0, lba, 1) < 0)
        return NULL;
    memcpy(k->sector, k->buf, 512);
    return k->sector;
}

static int usbd_write(device_t *dev, uint32_t lba) {
    disk_t *k = dev->priv;
    if(lba >= k->blocks)
        return -1;
    memcpy(k->buf, k->sector, 512);
    return rw10(k, 1, lba, 1) < 0 ? -1 : 1;
}

static int usbd_read_multi(device_t *dev, uint64_t lba, uint32_t count, void *buf) {
    disk_t *k = dev->priv;
    if(count == 0 || count > dev->max_multi || lba + count > k->blocks)
        return -1;
    if(rw10(k, 0, (uint32_t) lba, count) < 0)
        return -1;
    memcpy(buf, k->buf, count * 512);
    return 1;
}

static int usbd_write_multi(device_t *dev, uint64_t lba, uint32_t count, const void *buf) {
    disk_t *k = dev->priv;
    if(count == 0 || count > dev->max_multi || lba + count > k->blocks)
        return -1;
    memcpy(k->buf, buf, count * 512);
    return rw10(k, 1, (uint32_t) lba, count) < 0 ? -1 : 1;
}

/**
 * SYNCHRONIZE CACHE(10). A lot of flash drives have no cache and refuse it:
 * asked once
 */
static int usbd_flush(device_t *dev) {
    disk_t *k = dev->priv;
    uint8_t cb[10] = {SCSI_SYNC_CACHE10};
    if(k->no_flush)
        return 0;
    int r = scsi(k, cb, 10, 0, 0, NULL);
    if(r == -EIO && k->sense_key == SENSE_ILLEGAL_REQUEST) {
        k->no_flush = 1;
        return 0;
    }
    return r;
}

/* ------------------------------------------------------------------------- */
/* Driver                                                                    */
/* ------------------------------------------------------------------------- */

static void copy_trim(char *out, const uint8_t *in, int len) {
    memcpy(out, in, len);
    out[len] = 0;
    for(int i = 0; i < len; i++)
        if(out[i] < 32 || out[i] > 126)
            out[i] = ' ';
    while(len > 0 && out[len - 1] == ' ')
        out[--len] = 0;
}

// A free entry: never used, or a drive that was pulled out and is unmounted
static int free_disk(usb_hcd_t *hcd) {
    for(int i = 0; i < MAX_DISKS; i++)
        if(disks[i].udev == NULL || (disks[i].dma_hcd==hcd && disks[i].gone && !devs[i].mounted && !devs[i].volumes))
            return i;
    return -1;
}

/**
 * The drive becomes ready (TEST UNIT READY), its size (READ CAPACITY)
 */
static int disk_ready(disk_t *k, const char *name) {
    uint8_t tur[6] = {SCSI_TEST_UNIT_READY, 0, 0, 0, 0, 0};
    int ready = 0;
    // Drives often say NOT READY or UNIT ATTENTION for a while after they appear
    for(int i = 0; i < 50 && !ready; i++) {
        int r = scsi(k, tur, 6, 0, 0, NULL);
        if(r == 0)
            ready = 1;
        else if(r != -EIO || (k->sense_key == SENSE_NOT_READY && k->asc == 0x3A))
            break;      // gone, or no medium (card reader)
        else
            wait_ms(100);
    }
    if(!ready) {
        if(k->sense_key == SENSE_NOT_READY && k->asc == 0x3A)
            printk("usb-storage: %s: no medium\n", name);
        else
            printk(KERN_WARNING "usb-storage: %s: not ready (sense %x/%02x/%02x)\n", name, k->sense_key,
                   k->asc, k->ascq);
        return 0;
    }
    uint8_t cap[10] = {SCSI_READ_CAPACITY10, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    uint32_t got = 0;
    if(scsi(k, cap, 10, 1, 8, &got) < 0 || got < 8) {
        printk(KERN_WARNING "usb-storage: %s: READ CAPACITY failed\n", name);
        return 0;
    }
    uint32_t last = get32be(k->buf), bs = get32be(k->buf + 4);
    if(last == 0xFFFFFFFF) {
        printk(KERN_WARNING "usb-storage: %s: drives over 2 TB aren't supported\n", name);
        return 0;
    }
    if(bs != 512) {
        printk(KERN_WARNING "usb-storage: %s: %u byte blocks aren't supported\n", name, bs);
        return 0;
    }
    k->block_size = bs;
    k->blocks = (uint64_t) last + 1;
    return 1;
}

static int storage_probe(usb_device_t *d, const uint8_t *iface, int len) {
    usb_endpoint_t ep, *in = NULL, *out = NULL;
    int pos = 0;
    while(usb_parse_endpoint(iface, len, &pos, &ep)) {
        if(ep.type != USB_EP_BULK)
            continue;
        if((ep.addr & 0x80) && in == NULL)
            in = usb_get_endpoint(d, ep.addr);
        else if(!(ep.addr & 0x80) && out == NULL)
            out = usb_get_endpoint(d, ep.addr);
    }
    if(in == NULL || out == NULL) {
        printk(KERN_WARNING "usb-storage: %s: no bulk endpoints\n", d->name);
        return -1;
    }
    int i = free_disk(d->hcd);
    if(i < 0) {
        printk(KERN_WARNING "usb-storage: %s: too many drives\n", d->name);
        return -1;
    }
    disk_t *k = &disks[i];
    // The buffers of an entry are kept for the next drive
    uint8_t *buf = k->buf, *cmd = k->cmd;
    uint64_t buf_phys = k->buf_phys, cmd_phys = k->cmd_phys;
    memset(k, 0, sizeof(*k));
    if(!buf) {
        buf=usb_dma_alloc(d,BUF_PAGES*PAGE_SIZE,&buf_phys);
        cmd=usb_dma_alloc(d,PAGE_SIZE,&cmd_phys);
        if(!buf || !cmd) {
            if(buf) (void)usb_dma_free(d,buf,BUF_PAGES*PAGE_SIZE,buf_phys);
            if(cmd) (void)usb_dma_free(d,cmd,PAGE_SIZE,cmd_phys);
            printk(KERN_ERR "usb-storage: no DMA memory\n");
            return -1;
        }
    }
    k->dma_hcd=d->hcd;
    k->buf = buf;
    k->cmd = cmd;
    k->buf_phys = buf_phys;
    k->cmd_phys = cmd_phys;
    k->udev = d;
    k->in = in;
    k->out = out;
    k->iface = iface[2];
    k->registered = devs[i].id == DEV_ID_USB + i;
    strlcpy(k->usbname, d->name, sizeof(k->usbname));

    char name[16];
    snprintf(name, sizeof(name), "usb%d", i);
    // GET MAX LUN: a stall means one LUN (only LUN 0 is used)
    uint8_t lun = 0;
    if(usb_control(d, USB_DIR_IN | USB_TYPE_CLASS | USB_RECIP_INTERFACE, 0xFE, 0, k->iface, &lun, 1) == 1)
        k->max_lun = lun;
    uint8_t inq[6] = {SCSI_INQUIRY, 0, 0, 0, 36, 0};
    uint32_t got = 0;
    if(scsi(k, inq, 6, 1, 36, &got) < 0 || got < 32) {
        printk(KERN_WARNING "usb-storage: %s: INQUIRY failed\n", d->name);
        k->gone = 1;
        return -1;
    }
    if((k->buf[0] & 0x1F) != 0) {
        printk("usb-storage: %s: not a disk (SCSI type %u)\n", d->name, k->buf[0] & 0x1F);
        k->gone = 1;
        return -1;
    }
    copy_trim(k->vendor, k->buf + 8, 8);
    copy_trim(k->product, k->buf + 16, 16);
    if(!disk_ready(k, d->name)) {
        k->gone = 1;
        return -1;
    }

    device_t *dev = &devs[i];
    memset(dev, 0, sizeof(*dev));
    dev->id = DEV_ID_USB + i;
    dev->type = DEV_USB;
    strcpy(dev->mount, name);
    snprintf(dev->model, sizeof(dev->model), "%s %s", k->vendor, k->product);
    dev->read = usbd_read;
    dev->write = usbd_write;
    dev->read_multi = usbd_read_multi;
    dev->write_multi = usbd_write_multi;
    dev->flush = usbd_flush;
    dev->max_multi = MULTI_MAX;
    dev->iobuf = k->sector;
    dev->priv = k;
    dev->sectors = k->blocks;
    dev->block_size = k->block_size;
    d->priv = k;
    block_invalidate(dev);
    printk("usb-storage: %s: %s, %lu MB (%s)\n", name, dev->model, (unsigned long) (k->blocks / 2048), d->name);
    device_register(dev);
    k->registered = 1;
    // After boot: mounted now (at boot vfs_mount_boot does it)
    if(usb_running())
        vfs_mount_disk(dev);
    return 0;
}

static void storage_disconnect(usb_device_t *d) {
    disk_t *k = d->priv;
    if(k == NULL)
        return;
    int i = k - disks;
    device_t *dev = &devs[i];
    k->gone = 1;
    block_invalidate(dev);
    if(dev->mounted) {
        char path[32];
        snprintf(path, sizeof(path), "/mnt/%s", dev->mount);
        if(vfs_unmount(path) == 0)
            printk("usb-storage: %s: unmounted %s\n", dev->mount, path);
        else
            printk(KERN_WARNING "usb-storage: %s: pulled out while in use (%s stays, I/O fails)\n", dev->mount,
                   path);
    }
    ext4_unmount_device(dev);
}

static usb_class_driver_t storage_driver = {
    .name = "usb-storage",
    .cls = USB_CLASS_MASS_STORAGE,
    .subclass = 0x06,
    .protocol = 0x50,
    .probe = storage_probe,
    .disconnect = storage_disconnect,
    .keeps_device = 1,
};

void usb_storage_init() {
    usb_register_driver(&storage_driver);
}

void usb_storage_inspect(info_buf_t *b) {
    for(int i = 0; i < MAX_DISKS; i++) {
        disk_t *k = &disks[i];
        if(!k->registered || k->blocks == 0)
            continue;
        props_t p = {.b = b};
        snprintf(p.device, sizeof(p.device), "usb/%s", k->usbname);
        prop_part(&p, "%s", devs[i].mount);
        prop_text(&p, "model", "%s %s", k->vendor, k->product);
        prop_number(&p, "blocks", k->blocks);
        prop_number(&p, "block size", k->block_size);
        prop_number(&p, "errors", k->errors);
        prop_number(&p, "resets", k->resets);
        prop_flag(&p, "pulled out", k->gone);
    }
}
