/*
 * The state of the drivers as named values (kernel/include/proc/props.h)
 */

#include <drivers/pci.h>
#include <drivers/usb.h>
#include <drivers/iommu.h>
#include <proc/props.h>
#include <shared/string.h>
#include <stdarg.h>

static mx_property_record_t *add(props_t *p, const char *name, uint32_t kind, uint64_t v) {
    mx_property_record_t *r = info_next(p->b);
    if(r == NULL)
        return NULL;
    strlcpy(r->device, p->device, sizeof(r->device));
    strlcpy(r->part, p->part, sizeof(r->part));
    strlcpy(r->name, name, sizeof(r->name));
    r->kind = kind;
    r->value = v;
    return r;
}

void prop_part(props_t *p, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vsnprintf(p->part, sizeof(p->part), (char *) fmt, args);
    va_end(args);
}

void prop_number(props_t *p, const char *name, uint64_t v) {
    add(p, name, MX_PROPERTY_NUMBER, v);
}

void prop_hex(props_t *p, const char *name, uint64_t v) {
    add(p, name, MX_PROPERTY_HEX, v);
}

void prop_flag(props_t *p, const char *name, int on) {
    add(p, name, MX_PROPERTY_FLAG, on != 0);
}

void prop_text(props_t *p, const char *name, const char *fmt, ...) {
    mx_property_record_t *r = add(p, name, MX_PROPERTY_TEXT, 0);
    if(r == NULL)
        return;
    va_list args;
    va_start(args, fmt);
    vsnprintf(r->text, sizeof(r->text), (char *) fmt, args);
    va_end(args);
}

void prop_interrupts(props_t *p, const char *kind, uint32_t vector, uint64_t count) {
    prop_text(p, "interrupt kind", "%s", vector ? kind : "none (polled)");
    if(vector) {
        prop_hex(p, "vector", vector);
        prop_number(p, "interrupts", count);
    }
}

void driver_state_list(info_buf_t *b) {
    for(int i = 0; i < pci_count(); i++) {
        pci_dev_t *d = pci_get(i);
        const pci_driver_t *drv = pci_driver_of(d);
        if(drv == NULL || drv->inspect == NULL)
            continue;
        props_t p = {.b = b};
        char place[20];
        pci_dev_name(d, place, sizeof(place));
        snprintf(p.device, sizeof(p.device), "pci/%s", place);
        drv->inspect(d, &p);
    }
    usb_storage_inspect(b);
    iommu_inspect(b);
}
