/*
 * USB HID pointing devices: mice, and absolute ones like QEMU's usb-tablet
 *
 *  - any HID interface (class 3) with an interrupt IN endpoint is tried: its
 *    report descriptor is read and parsed; a Mouse or Pointer application
 *    collection with X and Y makes it a pointer (report protocol: buttons 1-5,
 *    X/Y relative or absolute, Wheel, AC Pan as the horizontal wheel; fields of
 *    any size, report IDs)
 *  - a boot mouse (subclass 1, protocol 2) whose descriptor gives nothing
 *    usable is switched to the boot protocol (fixed 3-4 byte reports)
 *  - kernel parameter usbhid=boot: boot mice always use the boot protocol
 *  - one URB per device stays queued on the interrupt endpoint; its complete()
 *    (the "usb-io" thread) turns the report into mouse_report(), the same path
 *    as the PS/2 mouse: everything ends up in the mouse input device
 *
 * Keyboards and other HID devices are not handled yet (probe says no).
 */

#include <drivers/usb.h>
#include <drivers/mouse.h>
#include <mm/mm.h>
#include <mm/paging.h>
#include <mm/kheap.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <boot_info.h>
#include <kmsg.h>

// HID class
#define HID_DT_HID          0x21
#define HID_DT_REPORT       0x22
#define HID_REQ_SET_IDLE    0x0A
#define HID_REQ_SET_PROTOCOL 0x0B
#define HID_SUBCLASS_BOOT   1
#define HID_PROTO_MOUSE     2

// Usages: page << 16 | id
#define U_GD_POINTER        0x00010001
#define U_GD_MOUSE          0x00010002
#define U_GD_X              0x00010030
#define U_GD_Y              0x00010031
#define U_GD_WHEEL          0x00010038
#define U_CONSUMER_AC_PAN   0x000C0238
#define PAGE_BUTTON         0x0009

#define MAX_REPORT_DESC     4096
#define MAX_ERRORS          50      // in a row: the device is given up

typedef struct {
    uint16_t bit;           // offset in the report, after the report ID byte
    uint8_t size;           // bits (0: no such field)
    uint8_t is_signed;
    int32_t lmin, lmax;
} hid_field_t;

typedef struct {
    uint8_t id;             // report ID (0: the device has none)
    uint8_t has_ids;
    uint8_t absolute;       // X and Y absolute (a tablet)
    uint8_t n_buttons;
    hid_field_t x, y, wheel, hwheel;
    hid_field_t buttons[MOUSE_BUTTONS];
} hid_layout_t;

typedef struct {
    usb_device_t *dev;
    usb_endpoint_t *ep;
    usb_urb_t urb;
    uint8_t *buf;           // one DMA page
    uint64_t buf_phys;
    hid_layout_t lay;
    int boot;               // boot protocol
    uint32_t held;          // buttons (mouse_report)
    int errors;
    int has_wheel;
} hid_t;

/* ------------------------------------------------------------------------- */
/* Report descriptor                                                         */
/* ------------------------------------------------------------------------- */

#define MAX_USAGES  16
#define MAX_IDS     16
#define MAX_PUSH    4

typedef struct {
    uint32_t page;
    int32_t lmin, lmax;
    uint32_t rsize, rcount;
    uint32_t rid;
} hid_global_t;

/**
 * Offsets of the input reports: one running bit count per report ID
 */
typedef struct {
    uint8_t id[MAX_IDS];
    uint32_t bits[MAX_IDS];
    int n;
} report_bits_t;

static uint32_t *bits_of(report_bits_t *rb, uint8_t id) {
    for(int i = 0; i < rb->n; i++)
        if(rb->id[i] == id)
            return &rb->bits[i];
    if(rb->n == MAX_IDS)
        return NULL;
    rb->id[rb->n] = id;
    rb->bits[rb->n] = 0;
    return &rb->bits[rb->n++];
}

static void set_field(hid_field_t *f, uint32_t bit, const hid_global_t *g) {
    f->bit = bit;
    f->size = g->rsize;
    f->lmin = g->lmin;
    f->lmax = g->lmax;
    f->is_signed = g->lmin < 0;
}

/**
 * Finds the pointer report in a report descriptor. 1: found (lay filled)
 */
static int parse_report_desc(const uint8_t *d, int len, hid_layout_t *lay) {
    hid_global_t g, stack[MAX_PUSH];
    int sp = 0;
    memset(&g, 0, sizeof(g));
    uint32_t usages[MAX_USAGES];
    int n_usages = 0;
    uint32_t umin = 0, umax = 0;
    int have_min = 0, have_max = 0;
    report_bits_t rb;
    rb.n = 0;
    int depth = 0, pointer_depth = 0;   // inside a Mouse/Pointer application collection
    hid_layout_t cur;                   // the fields of the report being built (ID g.rid)
    int found = 0;
    memset(lay, 0, sizeof(*lay));
    memset(&cur, 0, sizeof(cur));
    int chosen_id = -1;

    for(int p = 0; p < len;) {
        uint8_t prefix = d[p];
        if(prefix == 0xFE) {        // long item
            if(p + 2 >= len)
                break;
            p += 3 + d[p + 1];
            continue;
        }
        int size = prefix & 3;
        if(size == 3)
            size = 4;
        int type = (prefix >> 2) & 3, tag = prefix >> 4;
        if(p + 1 + size > len)
            break;
        uint32_t uval = 0;
        for(int i = 0; i < size; i++)
            uval |= (uint32_t) d[p + 1 + i] << (8 * i);
        int32_t sval = (int32_t) uval;
        if(size == 1)
            sval = (int8_t) uval;
        else if(size == 2)
            sval = (int16_t) uval;
        p += 1 + size;

        if(type == 1) {             // global
            switch(tag) {
            case 0x0: g.page = uval; break;
            case 0x1: g.lmin = sval; break;
            case 0x2: g.lmax = g.lmin < 0 ? sval : (int32_t)uval; break;
            case 0x7: g.rsize = uval; break;
            case 0x8:
                g.rid = uval;
                lay->has_ids = 1;
                break;
            case 0x9: g.rcount = uval; break;
            case 0xA:
                if(sp < MAX_PUSH)
                    stack[sp++] = g;
                break;
            case 0xB:
                if(sp > 0)
                    g = stack[--sp];
                break;
            }
            continue;
        }
        if(type == 2) {             // local
            uint32_t u = size == 4 ? uval : (g.page << 16) | (uval & 0xFFFF);
            switch(tag) {
            case 0x0:
                if(n_usages < MAX_USAGES)
                    usages[n_usages++] = u;
                break;
            case 0x1: umin = u; have_min = 1; break;
            case 0x2: umax = u; have_max = 1; break;
            }
            continue;
        }
        if(type != 0)
            continue;
        // Main items
        if(tag == 0xA) {            // Collection
            depth++;
            uint32_t u = n_usages ? usages[0] : have_min ? umin : 0;
            if(uval == 1 && pointer_depth == 0 && (u == U_GD_MOUSE || u == U_GD_POINTER))
                pointer_depth = depth;
        } else if(tag == 0xC) {     // End Collection
            if(depth == pointer_depth)
                pointer_depth = 0;
            if(depth > 0)
                depth--;
        } else if(tag == 0x8) {     // Input
            uint32_t *bits = bits_of(&rb, (uint8_t) g.rid);
            uint32_t start = bits ? *bits : 0;
            int constant = uval & 1, variable = (uval >> 1) & 1, relative = (uval >> 2) & 1;
            if(bits)
                *bits += g.rsize * g.rcount;
            if(constant || !variable || !pointer_depth || g.rsize == 0 || g.rsize > 32 || bits == NULL ||
               (chosen_id >= 0 && (uint32_t) chosen_id != g.rid))
                goto clear_local;
            if(cur.id != g.rid) {
                memset(&cur, 0, sizeof(cur));
                cur.id = g.rid;
            }
            for(uint32_t i = 0; i < g.rcount; i++) {
                uint32_t u;
                if(have_min && have_max)
                    u = umin + i <= umax ? umin + i : umax;
                else if(n_usages)
                    u = usages[i < (uint32_t) n_usages ? i : (uint32_t) n_usages - 1];
                else
                    continue;
                uint32_t bit = start + i * g.rsize;
                if(bit + g.rsize > 0xFFFF)
                    break;
                if(u >> 16 == PAGE_BUTTON) {
                    uint32_t b = u & 0xFFFF;
                    if(b >= 1 && b <= MOUSE_BUTTONS && g.rsize >= 1) {
                        set_field(&cur.buttons[b - 1], bit, &g);
                        if(b > cur.n_buttons)
                            cur.n_buttons = b;
                    }
                } else if(u == U_GD_X) {
                    set_field(&cur.x, bit, &g);
                    cur.absolute = !relative;
                } else if(u == U_GD_Y) {
                    set_field(&cur.y, bit, &g);
                } else if(u == U_GD_WHEEL && relative) {
                    set_field(&cur.wheel, bit, &g);
                } else if(u == U_CONSUMER_AC_PAN && relative) {
                    set_field(&cur.hwheel, bit, &g);
                }
            }
            if(cur.x.size && cur.y.size && chosen_id < 0)
                chosen_id = g.rid;
            if(chosen_id >= 0 && cur.id == (uint32_t) chosen_id) {
                uint8_t ids = lay->has_ids;
                *lay = cur;
                lay->has_ids = ids;
                found = 1;
            }
        }
clear_local:
        // Main items end the local state
        n_usages = 0;
        have_min = have_max = 0;
    }
    return found;
}

static void boot_layout(hid_layout_t *lay) {
    memset(lay, 0, sizeof(*lay));
    hid_global_t g;
    memset(&g, 0, sizeof(g));
    g.rsize = 1;
    g.lmax = 1;
    for(int i = 0; i < 3; i++)
        set_field(&lay->buttons[i], i, &g);
    lay->n_buttons = 3;
    g.rsize = 8;
    g.lmin = -127;
    g.lmax = 127;
    set_field(&lay->x, 8, &g);
    set_field(&lay->y, 16, &g);
    set_field(&lay->wheel, 24, &g);     // not in the standard, most mice send it
}

/* ------------------------------------------------------------------------- */
/* Reports                                                                   */
/* ------------------------------------------------------------------------- */

// The field's value in a report of n bytes (0 if it isn't inside)
static int32_t field_value(const hid_field_t *f, const uint8_t *r, int n) {
    if(f->size == 0 || (int) ((f->bit + f->size + 7) / 8) > n)
        return 0;
    uint64_t v = 0;
    int first = f->bit / 8, last = (f->bit + f->size - 1) / 8;
    for(int i = last; i >= first; i--)
        v = (v << 8) | r[i];
    v >>= f->bit % 8;
    uint32_t mask = f->size == 32 ? 0xFFFFFFFFu : (1u << f->size) - 1;
    uint32_t u = (uint32_t) v & mask;
    if(f->is_signed && f->size < 32 && (u & (1u << (f->size - 1))))
        return (int32_t) (u | ~mask);
    return (int32_t) u;
}

static void hid_report(hid_t *h, const uint8_t *r, int n) {
    hid_layout_t *l = &h->lay;
    if(l->has_ids && !h->boot) {
        if(n < 1 || r[0] != l->id)
            return;     // another report of the device (media keys, ...)
        r++;
        n--;
    }
    if(n <= 0)
        return;
    /* A short report must not synthesize releases or absolute coordinates. */
    hid_field_t *required[] = { &l->x, &l->y };
    for(unsigned i = 0; i < sizeof(required) / sizeof(required[0]); i++)
        if(!required[i]->size || (required[i]->bit + required[i]->size + 7u) / 8u > (unsigned)n)
            return;
    for(int i = 0; i < MOUSE_BUTTONS; i++)
        if(l->buttons[i].size && (l->buttons[i].bit + l->buttons[i].size + 7u) / 8u > (unsigned)n)
            return;
    uint32_t buttons = 0;
    for(int i = 0; i < MOUSE_BUTTONS; i++)
        if(l->buttons[i].size && field_value(&l->buttons[i], r, n))
            buttons |= 1u << i;
    int wheel = field_value(&l->wheel, r, n), hwheel = field_value(&l->hwheel, r, n);
    if(h->boot && n < 4)
        wheel = 0;
    if(l->absolute) {
        int64_t x = (int64_t)field_value(&l->x, r, n) - l->x.lmin, y = (int64_t)field_value(&l->y, r, n) - l->y.lmin;
        int64_t xr = (int64_t)l->x.lmax - l->x.lmin, yr = (int64_t)l->y.lmax - l->y.lmin;
        mouse_report_abs(&h->held, x < 0 ? 0 : x, xr > 0 ? xr : 1, y < 0 ? 0 : y, yr > 0 ? yr : 1, wheel, hwheel,
                         buttons);
    } else {
        mouse_report(&h->held, field_value(&l->x, r, n), field_value(&l->y, r, n), wheel, hwheel, buttons);
    }
}

static void hid_complete(usb_urb_t *u, int status) {
    hid_t *h = u->ctx;
    if(status == -ENODEV)
        return;
    if(status < 0) {
        if(++h->errors == MAX_ERRORS) {
            printk(KERN_WARNING "usb-hid: %s: %d errors in a row, given up\n", h->dev->name, MAX_ERRORS);
            return;
        }
        if(status == -EPIPE)
            usb_clear_halt(h->dev, h->ep);     // a stall: the device's endpoint too
    } else {
        h->errors = 0;
        hid_report(h, h->buf, status);
    }
    int r = usb_submit(u);
    if(r == -EBUSY)
        xhci_defer_urb(u);
    else if(r < 0 && r != -ENODEV)
        printk(KERN_WARNING "usb-hid: %s: can't queue a transfer (%d)\n", h->dev->name, r);
}

/* ------------------------------------------------------------------------- */
/* Probe                                                                     */
/* ------------------------------------------------------------------------- */

static int hid_class_request(usb_device_t *d, uint8_t req, uint16_t value, uint8_t ifnum) {
    return usb_control(d, USB_DIR_OUT | USB_TYPE_CLASS | USB_RECIP_INTERFACE, req, value, ifnum, NULL, 0);
}

// wDescriptorLength of the report descriptor in the HID descriptor (0: none)
static int report_desc_len(const uint8_t *iface, int len) {
    for(int p = iface[0]; p + 2 <= len && iface[p] >= 2; p += iface[p]) {
        const uint8_t *e = iface + p;
        if(e[1] != HID_DT_HID || e[0] < 9 || p + e[0] > len)
            continue;
        for(int i = 0; i < e[5] && 6 + 3 * i + 2 < e[0]; i++)
            if(e[6 + 3 * i] == HID_DT_REPORT)
                return e[7 + 3 * i] | (e[8 + 3 * i] << 8);
    }
    return 0;
}

static int hid_probe(usb_device_t *d, const uint8_t *iface, int len) {
    if(len < 9)
        return -EINVAL;
    uint8_t ifnum = iface[2], subclass = iface[6], proto = iface[7];
    usb_endpoint_t *ep = NULL, e;
    int pos = 0;
    while(ep == NULL && usb_parse_endpoint(iface, len, &pos, &e))
        if(e.type == USB_EP_INTERRUPT && (e.addr & 0x80))
            ep = usb_get_endpoint(d, e.addr);
    if(ep == NULL)
        return -ENODEV;

    char opt[8] = "";
    cmdline_get("usbhid", opt, sizeof(opt));
    int boot_mouse = subclass == HID_SUBCLASS_BOOT && proto == HID_PROTO_MOUSE;
    int force_boot = boot_mouse && strcmp(opt, "boot") == 0;

    hid_layout_t lay;
    int found = 0, rlen = report_desc_len(iface, len);
    if(!force_boot && rlen > 0) {
        if(rlen > MAX_REPORT_DESC)
            rlen = MAX_REPORT_DESC;
        uint8_t *desc = kmalloc(rlen);
        if(desc == NULL)
            return -ENOMEM;
        int n = usb_control(d, USB_DIR_IN | USB_TYPE_STANDARD | USB_RECIP_INTERFACE, USB_REQ_GET_DESCRIPTOR,
                            HID_DT_REPORT << 8, ifnum, desc, rlen);
        if(n > 0)
            found = parse_report_desc(desc, n, &lay);
        else
            printk(KERN_WARNING "usb-hid: %s: no report descriptor (%d)\n", d->name, n);
        kfree(desc);
    }
    int boot = 0;
    if(!found) {
        if(!boot_mouse)
            return -ENODEV;     // a keyboard, a game controller, ...
        boot = 1;
        boot_layout(&lay);
        int r = hid_class_request(d, HID_REQ_SET_PROTOCOL, 0, ifnum);
        if(r < 0) {
            printk(KERN_WARNING "usb-hid: %s: SET_PROTOCOL(boot) failed (%d)\n", d->name, r);
            return -EIO;
        }
    }
    // Reports only on a change (a stall here is fine: many mice don't know it)
    hid_class_request(d, HID_REQ_SET_IDLE, 0, ifnum);

    hid_t *h = kmalloc(sizeof(hid_t));
    if(h == NULL)
        return -ENOMEM;
    memset(h, 0, sizeof(*h));
    h->buf=usb_dma_alloc(d,PAGE_SIZE,&h->buf_phys);
    if(h->buf == NULL) {
        kfree(h);
        return -ENOMEM;
    }
    memset(h->buf, 0, 4096);
    h->dev = d;
    h->ep = ep;
    h->lay = lay;
    h->boot = boot;
    h->has_wheel = lay.wheel.size != 0;
    h->urb.dev = d;
    h->urb.ep = ep;
    h->urb.phys = h->buf_phys;
    uint32_t mps = ep->max_packet ? ep->max_packet : 8;
    h->urb.len = mps > 4096 ? 4096 : mps;
    h->urb.complete = hid_complete;
    h->urb.ctx = h;
    d->priv = h;

    printk("usb-hid: %s: %s (%s protocol, %d buttons%s%s%s), endpoint 0x%02x every %d\n", d->name,
           lay.absolute ? "absolute pointer" : "mouse", boot ? "boot" : "report", lay.n_buttons,
           h->has_wheel ? ", wheel" : "", lay.hwheel.size ? ", horizontal wheel" : "",
           lay.has_ids && !boot ? ", report IDs" : "", ep->addr, ep->interval);
    if(h->has_wheel)
        mouse_wheel_count(1);
    int r = usb_submit(&h->urb);
    if(r < 0) {
        printk(KERN_ERR "usb-hid: %s: can't queue a transfer (%d)\n", d->name, r);
        if(h->has_wheel)
            mouse_wheel_count(-1);
        d->priv = NULL;
        (void)usb_dma_free(d,h->buf,PAGE_SIZE,h->buf_phys);
        kfree(h);
        return r;
    }
    return 0;
}

// The URB is no longer queued and its complete() doesn't run (xhci.c)
static void hid_disconnect(usb_device_t *d) {
    hid_t *h = d->priv;
    if(h == NULL)
        return;
    // Buttons held when it was pulled out are released
    if(h->held)
        mouse_report(&h->held, 0, 0, 0, 0, 0);
    if(h->has_wheel)
        mouse_wheel_count(-1);
    d->priv = NULL;
    (void)usb_dma_free(d,h->buf,PAGE_SIZE,h->buf_phys);
    kfree(h);
}

static usb_class_driver_t hid_driver = {
    .name = "usb-hid",
    .cls = USB_CLASS_HID,
    .subclass = USB_ANY,
    .protocol = USB_ANY,
    .probe = hid_probe,
    .disconnect = hid_disconnect,
    .keeps_device = 0,
};

void usb_hid_init() {
    usb_register_driver(&hid_driver);
}
