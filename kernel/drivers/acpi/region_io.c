#include <drivers/acpi_region.h>
#include <drivers/io.h>
#include <drivers/mmio.h>
#include <shared/string.h>

static int memory_access(const struct acpi_region_grant *g, uint64_t offset,
                         unsigned width, int write, uint64_t *v) {
    if(!g->mmio || offset > 0xffffffffULL - (width - 1) ||
       (uintptr_t)g->mmio > ~(uintptr_t)0 - offset - (width - 1) ||
       (((uintptr_t)g->mmio + offset) & (width - 1)))
        return AML_BOUNDS;
    uint32_t off = offset;
    if(write) {
        switch(width) {
        case 1: mmio_write8(g->mmio, off, *v); break;
        case 2: mmio_write16(g->mmio, off, *v); break;
        case 4: mmio_write32(g->mmio, off, *v); break;
        case 8: mmio_write64(g->mmio, off, *v); break;
        default: return AML_UNSUPPORTED;
        }
    } else {
        switch(width) {
        case 1: *v = mmio_read8(g->mmio, off); break;
        case 2: *v = mmio_read16(g->mmio, off); break;
        case 4: *v = mmio_read32(g->mmio, off); break;
        case 8: *v = mmio_read64(g->mmio, off); break;
        default: return AML_UNSUPPORTED;
        }
    }
    return AML_OK;
}

static int port_access(uint64_t address, unsigned width, int write, uint64_t *v) {
    if(width > 4)
        return AML_UNSUPPORTED;
    if(address > 0x10000u - width)
        return AML_BOUNDS;
    uint16_t port = address;
    if(write) {
        switch(width) {
        case 1: outportb(port, *v); break;
        case 2: outportw(port, *v); break;
        case 4: outportl(port, *v); break;
        default: return AML_UNSUPPORTED;
        }
    } else {
        switch(width) {
        case 1: *v = inportb(port); break;
        case 2: *v = inportw(port); break;
        case 4: *v = inportl(port); break;
        default: return AML_UNSUPPORTED;
        }
    }
    return AML_OK;
}

static int config_access(const pci_dev_t *d, uint64_t address,
                         unsigned width, int write, uint64_t *v) {
    if(!d || width > 4)
        return AML_UNSUPPORTED;
    unsigned limit = d->ecam ? 4096 : 256;
    if(address > limit - width || d->dev >= 32 || d->func >= 8 ||
       (!d->ecam && d->segment))
        return AML_BOUNDS;
    uint16_t off = address;
    if(write) {
        switch(width) {
        case 1: pci_config_write8(d->segment,d->bus,d->dev,d->func,off,*v); break;
        case 2: pci_config_write16(d->segment,d->bus,d->dev,d->func,off,*v); break;
        case 4: pci_config_write32(d->segment,d->bus,d->dev,d->func,off,*v); break;
        default: return AML_UNSUPPORTED;
        }
    } else {
        switch(width) {
        case 1: *v = pci_config_read8(d->segment,d->bus,d->dev,d->func,off); break;
        case 2: *v = pci_config_read16(d->segment,d->bus,d->dev,d->func,off); break;
        case 4: *v = pci_config_read32(d->segment,d->bus,d->dev,d->func,off); break;
        default: return AML_UNSUPPORTED;
        }
    }
    return AML_OK;
}

int acpi_region_access(void *context, const char *region, unsigned space,
                       uint64_t address, unsigned width, int write,
                       uint64_t *value) {
    const struct acpi_region_context *ctx = context;
    if(!ctx || !region || !value || (ctx->count && !ctx->grants) ||
       (width != 1 && width != 2 && width != 4 && width != 8) ||
       (address & (width - 1)))
        return AML_BAD_CODE;
    const struct acpi_region_grant *match = NULL;
    for(size_t i = 0; i < ctx->count; ++i) {
        const struct acpi_region_grant *g = &ctx->grants[i];
        if(!g->path || g->space != space || strcmp(g->path, region) ||
           address < g->base || width > g->length ||
           address - g->base > g->length - width)
            continue;
        if(match)
            return AML_BOUNDS;
        match = g;
    }
    if(!match || (write && !(match->permissions & ACPI_REGION_WRITE)))
        return AML_IO;
    switch(space) {
    case 0: return memory_access(match, address - match->base, width, write, value);
    case 1: return port_access(address, width, write, value);
    case 2: return config_access(match->pci, address, width, write, value);
    default: return AML_UNSUPPORTED;
    }
}
