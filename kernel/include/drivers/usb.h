#ifndef USB_H
#define USB_H

/*
 * USB: the interface between the host controller driver (kernel/drivers/usb/xhci.c),
 * the USB core (kernel/drivers/usb/usb.c) and the class drivers (usb_storage.c).
 * The class drivers know nothing about TRBs, the host controller driver
 * nothing about SCSI.
 */

#include <types.h>
#include <proc/mutex.h>

// Speeds (the xHCI default Protocol Speed IDs)
#define USB_SPEED_FULL      1
#define USB_SPEED_LOW       2
#define USB_SPEED_HIGH      3
#define USB_SPEED_SUPER     4
#define USB_SPEED_SUPER_PLUS 5

// Standard requests
#define USB_REQ_GET_STATUS          0x00
#define USB_REQ_CLEAR_FEATURE       0x01
#define USB_REQ_SET_FEATURE         0x03
#define USB_REQ_SET_ADDRESS         0x05
#define USB_REQ_GET_DESCRIPTOR      0x06
#define USB_REQ_GET_CONFIGURATION   0x08
#define USB_REQ_SET_CONFIGURATION   0x09

// bmRequestType
#define USB_DIR_OUT         0x00
#define USB_DIR_IN          0x80
#define USB_TYPE_STANDARD   0x00
#define USB_TYPE_CLASS      0x20
#define USB_RECIP_DEVICE    0x00
#define USB_RECIP_INTERFACE 0x01
#define USB_RECIP_ENDPOINT  0x02

#define USB_FEATURE_ENDPOINT_HALT   0

// Descriptor types
#define USB_DT_DEVICE       1
#define USB_DT_CONFIG       2
#define USB_DT_STRING       3
#define USB_DT_INTERFACE    4
#define USB_DT_ENDPOINT     5
#define USB_DT_SS_EP_COMP   48

// Endpoint types (bmAttributes & 3)
#define USB_EP_CONTROL      0
#define USB_EP_ISOC         1
#define USB_EP_BULK         2
#define USB_EP_INTERRUPT    3

// Classes
#define USB_CLASS_HID           0x03
#define USB_CLASS_MASS_STORAGE  0x08
#define USB_CLASS_HUB           0x09

typedef struct usb_setup {
    uint8_t bmRequestType;
    uint8_t bRequest;
    uint16_t wValue;
    uint16_t wIndex;
    uint16_t wLength;
} __attribute__((packed)) usb_setup_t;

typedef struct usb_endpoint {
    uint8_t addr;           // bEndpointAddress (bit 7: IN)
    uint8_t type;           // USB_EP_*
    uint16_t max_packet;
    uint8_t max_burst;      // SuperSpeed Endpoint Companion
    uint8_t interval;
    void *hc;               // host controller data
} usb_endpoint_t;

struct usb_hcd;
struct usb_class_driver;

#define USB_MAX_INTERFACES  8
#define USB_MAX_EPS         16

typedef struct usb_device {
    struct usb_hcd *hcd;
    void *hc;               // host controller data (the xHCI slot)
    int port;               // root hub port (1 based)
    int speed;              // USB_SPEED_*
    uint16_t vendor, product, bcd_usb;
    uint8_t dev_class, dev_subclass, dev_protocol;
    uint8_t config_value;
    uint8_t dev_desc[18];
    uint8_t *config_desc;   // the whole configuration descriptor
    uint16_t config_len;
    usb_endpoint_t ep0;
    usb_endpoint_t eps[USB_MAX_EPS];    // the endpoints of the configuration (alternate setting 0)
    uint8_t n_eps;
    uint8_t configured;     // SET_CONFIGURATION done
    mutex_t ctrl_lock;      // one control transfer at a time
    volatile int gone;      // disconnected: I/O fails
    const struct usb_class_driver *driver;
    void *priv;             // data of the class driver
    char name[16];          // "1-3": controller-port
    char product_str[48], maker_str[48];
    // The first interfaces (for MX_INFO_USB_DEVICES)
    uint8_t n_ifaces;
    uint8_t if_class[USB_MAX_INTERFACES], if_subclass[USB_MAX_INTERFACES], if_protocol[USB_MAX_INTERFACES];
} usb_device_t;

/*
 * A transfer that completes later (interrupt IN endpoints: HID reports). The
 * host controller driver queues it and returns at once; when the device sends
 * data (which may be never), complete() runs in the "usb-io" kernel thread
 * with status = the bytes received or a negative errno (-ENODEV: the device is
 * gone). complete() may submit the URB again. Once the device is disconnected
 * no complete() runs any more, and none is running when the class driver's
 * disconnect is called
 */
typedef struct usb_urb {
    struct usb_device *dev;
    usb_endpoint_t *ep;
    uint64_t phys;          // controller DMA address (not necessarily physical)
    uint32_t len;
    void (*complete)(struct usb_urb *u, int status);
    void *ctx;              // for the class driver
    struct usb_urb *retry_next; // xHCI deferred submission list
} usb_urb_t;

/*
 * What a host controller driver gives the USB core. Results: >= 0 bytes
 * transferred, or a negative errno: -EPIPE (stall), -EIO, -ETIMEDOUT, -ENODEV (gone)
 */
typedef struct usb_hcd_ops {
    void *(*dma_alloc)(struct usb_hcd *h,size_t bytes,uint64_t *bus);
    int (*dma_free)(struct usb_hcd *h,void *cpu,size_t bytes,uint64_t bus);
    // Control transfer on endpoint 0; data: wLength bytes (in or out), at most 4096
    int (*control)(usb_device_t *d, const usb_setup_t *s, void *data);
    // Bulk transfer at a contiguous controller DMA address
    int (*bulk)(usb_device_t *d, usb_endpoint_t *ep, uint64_t phys, uint32_t len);
    // Makes the endpoints usable (before SET_CONFIGURATION)
    int (*add_endpoints)(usb_device_t *d, usb_endpoint_t **eps, int n);
    // Host side of an endpoint back to a clean state: ring emptied, sequence 0
    // (after a stall, or with CLEAR_FEATURE(ENDPOINT_HALT) on the device)
    int (*reset_endpoint)(usb_device_t *d, usb_endpoint_t *ep);
    // Queues an interrupt IN transfer (usb_urb_t); 0 or a negative errno
    int (*submit)(usb_device_t *d, usb_urb_t *u);
} usb_hcd_ops_t;

typedef struct usb_hcd {
    const usb_hcd_ops_t *ops;
    void *priv;
    int index;              // controller number (1 based, in device names)
} usb_hcd_t;

typedef struct usb_class_driver {
    const char *name;
    uint8_t cls, subclass, protocol;     // of an interface; 0xFF: any
    // 0: the device is taken. iface: the interface descriptor and what follows it
    // (its endpoints) up to the next interface, len bytes
    int (*probe)(usb_device_t *d, const uint8_t *iface, int len);
    // The device was disconnected (I/O fails from now on)
    void (*disconnect)(usb_device_t *d);
    // 1: the driver keeps pointers to the usb_device_t after disconnect (its
    // memory is never freed); 0: the host controller driver frees it
    int keeps_device;
    struct usb_class_driver *next;
} usb_class_driver_t;

#define USB_ANY 0xFF

void usb_register_driver(usb_class_driver_t *drv);

// Called by the host controller driver: a device was addressed on a port.
// Reads the descriptors and gives it to a class driver. 0 on success
int usb_new_device(usb_device_t *d);
// The device is gone (the host controller driver frees its own data later)
void usb_disconnect(usb_device_t *d);

// Requests (sleep: process or kernel thread context)
int usb_control(usb_device_t *d, uint8_t type, uint8_t req, uint16_t value, uint16_t index,
                void *data, uint16_t len);
int usb_get_descriptor(usb_device_t *d, uint8_t type, uint8_t index, void *buf, uint16_t len);
int usb_clear_halt(usb_device_t *d, usb_endpoint_t *ep);
// Queues u (u->dev, u->ep, the buffer and complete filled in)
int usb_submit(usb_urb_t *u);
void *usb_dma_alloc(usb_device_t *d,size_t bytes,uint64_t *bus);
int usb_dma_free(usb_device_t *d,void *cpu,size_t bytes,uint64_t bus);
// Finds the next endpoint descriptor in an interface (with its SuperSpeed companion)
int usb_parse_endpoint(const uint8_t *iface, int len, int *pos, usb_endpoint_t *ep);
// The configured endpoint with this address (NULL: none)
usb_endpoint_t *usb_get_endpoint(usb_device_t *d, uint8_t addr);

const char *usb_speed_name(int speed);
struct info_buf;
void usb_device_info(struct info_buf *b, usb_device_t *d);  // its record of MX_INFO_USB_DEVICES

// Starts the controllers and the class drivers (kmain, before vfs_mount_boot):
// the devices plugged in at boot are found before the root filesystem is chosen
void usb_init();
// The "usb" kernel thread: devices plugged in and out later (needs the scheduler)
void usb_start();
// 1 once the "usb" thread runs (after the root filesystem is mounted)
int usb_running();
// Class drivers
void usb_storage_init();
void usb_storage_inspect(struct info_buf *b);   // the drives, for MX_INFO_DRIVER_STATE
void usb_hid_init();
// The host controller driver
void xhci_init();
void usb_devices_list(struct info_buf *b);  // MX_INFO_USB_DEVICES
void xhci_hotplug_main();
void xhci_io_main();
/* Called by an URB completion callback running in usb-io. */
void xhci_defer_urb(usb_urb_t *u);
int xhci_count();

#endif
