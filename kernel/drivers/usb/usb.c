/*
 * The USB core: between the host controller driver (xhci.c) and the class
 * drivers (usb_storage.c, usb_hid.c)
 *
 *  - a new device (addressed by the host controller driver): device and
 *    configuration descriptors, the strings for the log and /proc/usb
 *  - the interfaces (alternate setting 0) of the first configuration are
 *    matched against the class drivers; only a device some driver wants is
 *    configured (its endpoints, then SET_CONFIGURATION), the others just listed
 *  - no hubs: every device is on a root port
 */

#include <drivers/usb.h>
#include <proc/info.h>
#include <proc/proc.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <mm/kheap.h>
#include <boot_info.h>
#include <kmsg.h>

static usb_class_driver_t *drivers = NULL;
static int usb_off = 0;
static int running = 0;

void usb_register_driver(usb_class_driver_t *drv) {
    drv->next = drivers;
    drivers = drv;
}

const char *usb_speed_name(int speed) {
    switch(speed) {
    case USB_SPEED_LOW:
        return "low speed";
    case USB_SPEED_FULL:
        return "full speed";
    case USB_SPEED_HIGH:
        return "high speed";
    case USB_SPEED_SUPER:
        return "SuperSpeed";
    case USB_SPEED_SUPER_PLUS:
        return "SuperSpeed+";
    default:
        return "?";
    }
}

int usb_control(usb_device_t *d, uint8_t type, uint8_t req, uint16_t value, uint16_t index,
                void *data, uint16_t len) {
    if(d->gone)
        return -ENODEV;
    usb_setup_t s = {type, req, value, index, len};
    mutex_lock(&d->ctrl_lock);
    int r = d->hcd->ops->control(d, &s, data);
    mutex_unlock(&d->ctrl_lock);
    return r;
}

int usb_get_descriptor(usb_device_t *d, uint8_t type, uint8_t index, void *buf, uint16_t len) {
    return usb_control(d, USB_DIR_IN | USB_TYPE_STANDARD | USB_RECIP_DEVICE, USB_REQ_GET_DESCRIPTOR,
                       ((uint16_t) type << 8) | index, 0, buf, len);
}

static int usb_get_descriptor_lang(usb_device_t *d, uint8_t index, uint16_t lang, void *buf, uint16_t len) {
    return usb_control(d, USB_DIR_IN | USB_TYPE_STANDARD | USB_RECIP_DEVICE, USB_REQ_GET_DESCRIPTOR,
                       ((uint16_t) USB_DT_STRING << 8) | index, lang, buf, len);
}

int usb_clear_halt(usb_device_t *d, usb_endpoint_t *ep) {
    int r = usb_control(d, USB_DIR_OUT | USB_TYPE_STANDARD | USB_RECIP_ENDPOINT, USB_REQ_CLEAR_FEATURE,
                        USB_FEATURE_ENDPOINT_HALT, ep->addr, NULL, 0);
    int h = d->hcd->ops->reset_endpoint(d, ep);
    return r < 0 ? r : h;
}

int usb_submit(usb_urb_t *u) {
    usb_device_t *d = u->dev;
    if(d->gone)
        return -ENODEV;
    return d->hcd->ops->submit(d, u);
}

usb_endpoint_t *usb_get_endpoint(usb_device_t *d, uint8_t addr) {
    for(int i = 0; i < d->n_eps; i++)
        if(d->eps[i].addr == addr)
            return &d->eps[i];
    return NULL;
}

/**
 * The next endpoint of the interface at iface (len bytes, up to the next
 * interface): 1 and *ep filled, 0 at the end. *pos starts at 0
 */
int usb_parse_endpoint(const uint8_t *iface, int len, int *pos, usb_endpoint_t *ep) {
    int p = *pos;
    if(p == 0 && len >= 2)
        p = iface[0];       // skip the interface descriptor
    while(p + 2 <= len && iface[p] >= 2) {
        const uint8_t *e = iface + p;
        p += e[0];
        if(e[1] == USB_DT_INTERFACE)
            break;
        if(e[1] != USB_DT_ENDPOINT || e[0] < 7 || p > len)
            continue;
        memset(ep, 0, sizeof(*ep));
        ep->addr = e[2];
        ep->type = e[3] & 3;
        ep->max_packet = (e[4] | (e[5] << 8)) & 0x7FF;
        ep->interval = e[6];
        // SuperSpeed Endpoint Companion right after it
        if(p + 3 <= len && iface[p + 1] == USB_DT_SS_EP_COMP)
            ep->max_burst = iface[p + 2];
        *pos = p;
        return 1;
    }
    *pos = len;
    return 0;
}

// The extent of the interface descriptor at off: up to the next interface or the end
static int iface_len(const uint8_t *c, int total, int off) {
    int p = off + c[off];
    while(p + 2 <= total && c[p] >= 2 && c[p + 1] != USB_DT_INTERFACE)
        p += c[p];
    return (p > total ? total : p) - off;
}

static void get_string(usb_device_t *d, uint8_t index, uint16_t lang, char *out, int outlen) {
    out[0] = 0;
    if(index == 0 || lang == 0)
        return;
    uint8_t buf[255];
    int n = usb_get_descriptor_lang(d, index, lang, buf, sizeof(buf));
    if(n < 2 || buf[1] != USB_DT_STRING)
        return;
    if(buf[0] < n)
        n = buf[0];
    int k = 0;
    for(int i = 2; i + 1 < n && k < outlen - 1; i += 2) {
        uint16_t ch = buf[i] | (buf[i + 1] << 8);
        out[k++] = (ch >= 32 && ch < 127) ? (char) ch : '?';
    }
    out[k] = 0;
    while(k > 0 && out[k - 1] == ' ')
        out[--k] = 0;
}

static const usb_class_driver_t *match_driver(uint8_t cls, uint8_t sub, uint8_t proto) {
    for(usb_class_driver_t *drv = drivers; drv; drv = drv->next)
        if((drv->cls == USB_ANY || drv->cls == cls) && (drv->subclass == USB_ANY || drv->subclass == sub) &&
           (drv->protocol == USB_ANY || drv->protocol == proto))
            return drv;
    return NULL;
}

static const char *class_name(uint8_t cls) {
    switch(cls) {
    case 0x01: return "audio";
    case 0x02: return "communications";
    case 0x03: return "HID";
    case 0x06: return "imaging";
    case 0x07: return "printer";
    case 0x08: return "mass storage";
    case 0x09: return "hub";
    case 0x0A: return "CDC data";
    case 0x0B: return "smart card";
    case 0x0E: return "video";
    case 0xE0: return "wireless";
    case 0xEF: return "miscellaneous";
    case 0xFF: return "vendor specific";
    default: return "?";
    }
}

/**
 * A new device on a root port (addressed, endpoint 0 working)
 */
int usb_new_device(usb_device_t *d) {
    uint8_t *dd = d->dev_desc;
    int n = usb_get_descriptor(d, USB_DT_DEVICE, 0, dd, 18);
    if(n < 18) {
        printk(KERN_WARNING "USB: %s: no device descriptor (%d)\n", d->name, n);
        return -EIO;
    }
    d->bcd_usb = dd[2] | (dd[3] << 8);
    d->dev_class = dd[4];
    d->dev_subclass = dd[5];
    d->dev_protocol = dd[6];
    d->vendor = dd[8] | (dd[9] << 8);
    d->product = dd[10] | (dd[11] << 8);

    uint8_t head[9];
    n = usb_get_descriptor(d, USB_DT_CONFIG, 0, head, 9);
    if(n < 9) {
        printk(KERN_WARNING "USB: %s: no configuration descriptor (%d)\n", d->name, n);
        return -EIO;
    }
    uint16_t total = head[2] | (head[3] << 8);
    if(total < 9)
        total = 9;
    if(total > 4096)
        total = 4096;
    d->config_desc = kmalloc(total);
    if(d->config_desc == NULL)
        return -ENOMEM;
    n = usb_get_descriptor(d, USB_DT_CONFIG, 0, d->config_desc, total);
    if(n < 9) {
        printk(KERN_WARNING "USB: %s: configuration descriptor unreadable (%d)\n", d->name, n);
        return -EIO;
    }
    d->config_len = n;
    d->config_value = d->config_desc[5];

    // Strings (first language), only for the log and /proc/usb
    uint8_t langs[4];
    uint16_t lang = 0;
    if((dd[14] || dd[15]) && usb_get_descriptor(d, USB_DT_STRING, 0, langs, 4) >= 4)
        lang = langs[2] | (langs[3] << 8);
    get_string(d, dd[14], lang, d->maker_str, sizeof(d->maker_str));
    get_string(d, dd[15], lang, d->product_str, sizeof(d->product_str));

    // Interfaces (alternate setting 0) and their endpoints
    const uint8_t *c = d->config_desc;
    int want = 0;
    for(int off = c[0]; off + 2 <= d->config_len && c[off] >= 2; off += c[off]) {
        if(c[off + 1] != USB_DT_INTERFACE || c[off] < 9 || c[off + 3] != 0)
            continue;
        if(d->n_ifaces < USB_MAX_INTERFACES) {
            d->if_class[d->n_ifaces] = c[off + 5];
            d->if_subclass[d->n_ifaces] = c[off + 6];
            d->if_protocol[d->n_ifaces] = c[off + 7];
            d->n_ifaces++;
        }
        if(match_driver(c[off + 5], c[off + 6], c[off + 7]))
            want = 1;
        int len = iface_len(c, d->config_len, off), pos = 0;
        usb_endpoint_t ep;
        while(d->n_eps < USB_MAX_EPS && usb_parse_endpoint(c + off, len, &pos, &ep))
            d->eps[d->n_eps++] = ep;
    }

    uint8_t cls = d->dev_class ? d->dev_class : (d->n_ifaces ? d->if_class[0] : 0);
    printk("USB: %s: %04x:%04x %s%s%s, %s, %s\n", d->name, d->vendor, d->product, d->maker_str,
           d->maker_str[0] && d->product_str[0] ? " " : "", d->product_str, class_name(cls),
           usb_speed_name(d->speed));
    if(!want)
        return 0;

    // Configure: endpoints in the host controller, then the device
    usb_endpoint_t *list[USB_MAX_EPS];
    for(int i = 0; i < d->n_eps; i++)
        list[i] = &d->eps[i];
    if(d->hcd->ops->add_endpoints(d, list, d->n_eps) < 0)
        return 0;
    n = usb_control(d, USB_DIR_OUT | USB_TYPE_STANDARD | USB_RECIP_DEVICE, USB_REQ_SET_CONFIGURATION,
                    d->config_value, 0, NULL, 0);
    if(n < 0) {
        printk(KERN_WARNING "USB: %s: SET_CONFIGURATION failed (%d)\n", d->name, n);
        return 0;
    }
    d->configured = 1;

    for(int off = c[0]; off + 2 <= d->config_len && c[off] >= 2 && !d->driver; off += c[off]) {
        if(c[off + 1] != USB_DT_INTERFACE || c[off] < 9 || c[off + 3] != 0)
            continue;
        for(usb_class_driver_t *drv = drivers; drv; drv = drv->next) {
            if((drv->cls != USB_ANY && drv->cls != c[off + 5]) ||
               (drv->subclass != USB_ANY && drv->subclass != c[off + 6]) ||
               (drv->protocol != USB_ANY && drv->protocol != c[off + 7]))
                continue;
            if(drv->probe(d, c + off, iface_len(c, d->config_len, off)) == 0) {
                d->driver = drv;
                break;
            }
        }
    }
    return 0;
}

void usb_disconnect(usb_device_t *d) {
    d->gone = 1;
    printk("USB: %s: disconnected\n", d->name);
    if(d->driver && d->driver->disconnect)
        d->driver->disconnect(d);
}

void usb_device_text(textbuf_t *t, usb_device_t *d) {
    tb_printf(t, "  device %s: %04x:%04x USB %x.%02x, %s", d->name, d->vendor, d->product, d->bcd_usb >> 8,
              d->bcd_usb & 0xFF, usb_speed_name(d->speed));
    if(d->maker_str[0] || d->product_str[0])
        tb_printf(t, ", \"%s%s%s\"", d->maker_str, d->maker_str[0] && d->product_str[0] ? " " : "", d->product_str);
    tb_printf(t, "\n    interfaces:");
    for(int i = 0; i < d->n_ifaces; i++)
        tb_printf(t, " %02x/%02x/%02x (%s)", d->if_class[i], d->if_subclass[i], d->if_protocol[i],
                  class_name(d->if_class[i]));
    tb_printf(t, "; driver: %s\n", d->driver ? d->driver->name : "none");
}

void usb_device_info(info_buf_t *b, usb_device_t *d) {
    mx_usb_device_record_t *r = info_next(b);
    if(r == NULL)
        return;
    strncpy(r->name, d->name, sizeof(r->name) - 1);
    strncpy(r->manufacturer, d->maker_str, sizeof(r->manufacturer) - 1);
    strncpy(r->product, d->product_str, sizeof(r->product) - 1);
    strncpy(r->speed, usb_speed_name(d->speed), sizeof(r->speed) - 1);
    if(d->driver)
        strncpy(r->driver, d->driver->name, sizeof(r->driver) - 1);
    r->vendor_id = d->vendor;
    r->product_id = d->product;
    r->usb_version = d->bcd_usb;
    r->interfaces = d->n_ifaces;
    for(int i = 0; i < d->n_ifaces; i++) {
        r->interface[i].class_code = d->if_class[i];
        r->interface[i].subclass = d->if_subclass[i];
        r->interface[i].protocol = d->if_protocol[i];
    }
}

_Static_assert(MX_USB_INTERFACES == USB_MAX_INTERFACES, "mx_usb_device_record_t has all of if_class");

int usb_running() {
    return running;
}

void usb_init() {
    char v[4];
    if(cmdline_get("nousb", v, sizeof(v))) {
        usb_off = 1;
        printk(KERN_NOTICE "USB: off (nousb)\n");
        return;
    }
    usb_storage_init();
    usb_hid_init();
    xhci_init();
}

void usb_start() {
    if(usb_off || xhci_count() == 0)
        return;
    running = 1;
    start_kernel_proc("usb", &xhci_hotplug_main);
    start_kernel_proc("usb-io", &xhci_io_main);
}

void usb_text(textbuf_t *t) {
    if(usb_off) {
        tb_printf(t, "USB is off (nousb)\n");
        return;
    }
    if(xhci_count() == 0) {
        tb_printf(t, "No USB controllers (xHCI)\n");
        return;
    }
    xhci_text(t);
}
