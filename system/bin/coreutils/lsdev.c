#include "util.h"
#include <driver_client.h>

/*
 * lsdev: the devices and who drives them: a driver of the kernel, one in user
 * space (with its state and pid, from devmgr), or nobody. Then what is plugged into USB
 */

#define MAX_RECORDS 32

static const char *const states[] = { "?", "starting", "running", "restarting", "stopped" };

static uint32_t user_drivers(devmgr_record_t *r, uint32_t max) {
    mx_handle_t root, devmgr;
    if(mx_svc_root(&root) != MX_OK || mx_svc_connect(root, DEVMGR_SERVICE, &devmgr) != MX_OK)
        return 0;
    uint32_t n = 0;
    while(n < max) {
        devmgr_msg_t m = { .op = DEVMGR_OP_LIST, .value = n };
        if(devmgr_call(devmgr, &m, NULL) != MX_OK)
            break;
        r[n++] = m.record;
    }
    mx_handle_close(devmgr);
    return n;
}

static const char *usb_class(uint8_t class_code) {
    switch(class_code) {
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

static void print_usb(void) {
    uint32_t count;
    mx_usb_device_record_t *list = system_list(MX_INFO_USB_DEVICES, &count);
    if(list && count)
        printf("\nUSB    ID         USB    SPEED            DRIVER        CLASS (OF EACH INTERFACE), NAME\n");
    for(uint32_t i = 0; list && i < count; i++) {
        const mx_usb_device_record_t *d = &list[i];
        printf("%-6s %04x:%04x  %x.%02x  %-16s %-12s ", d->name, d->vendor_id, d->product_id, d->usb_version >> 8,
               d->usb_version & 0xFF, d->speed, d->driver[0] ? d->driver : "-");
        for(int k = 0; k < d->interfaces; k++)
            printf("%s%s", k ? ", " : " ", usb_class(d->interface[k].class_code));
        printf("; %s%s%s\n", d->manufacturer, d->manufacturer[0] ? " " : "", d->product);
    }
    free(list);
}

int main(void) {
    static devmgr_record_t records[MAX_RECORDS];
    uint32_t n = user_drivers(records, MAX_RECORDS);
    uint32_t count;
    mx_device_info_t *list = system_list(MX_INFO_DEVICES, &count);
    if(list == NULL) {
        fail("lsdev", "devices");
        return 1;
    }
    printf("DEVICE        ID         CLASS     IRQS  DRIVER\n");
    for(uint32_t i = 0; i < count; i++) {
        const mx_device_info_t *d = &list[i];
        printf("%-13s %04x:%04x  %02x:%02x:%02x  %4u  ", d->name, d->pci.vendor, d->pci.device, d->pci.class_code,
               d->pci.subclass, d->pci.progif, d->interrupts);
        const devmgr_record_t *r = NULL;
        for(uint32_t k = 0; k < n; k++)
            if(strcmp(records[k].device, d->name) == 0)
                r = &records[k];
        if(r)
            printf("%s: user space, %s, pid %d, restarts %u\n", r->name, states[r->state < 5 ? r->state : 0], r->pid,
                   r->restarts);
        else
            printf("%s\n", d->driver[0] ? d->driver : "-");
    }
    print_usb();
    return 0;
}
