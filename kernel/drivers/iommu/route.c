/* Firmware requester routing, diagnostic only. The result is not an
 * isolation group: PCI ACS, phantom functions, ATS and peer-to-peer policy
 * must be accounted for before granting access to an untrusted driver.
 */
#include <drivers/iommu.h>
#include <boot_info.h>
#include <drivers/acpi.h>
#include <drivers/pci.h>
#include <shared/errno.h>
#include "ivhd_entry.h"

static uint16_t u16(const uint8_t *p) {
    return p[0] | (uint16_t)p[1] << 8;
}
static uint64_t u64(const uint8_t *p) {
    uint64_t v = 0;
    for(unsigned i = 0; i < 8; i++)
        v |= (uint64_t)p[i] << (8 * i);
    return v;
}

int iommu_route_unit_index(enum iommu_kind kind, uint64_t base, uint16_t seg, unsigned type) {
    for(unsigned i = 0; i < iommu_unit_count(); i++) {
        const iommu_unit_t *u = iommu_unit_get(i);
        if(u->kind == kind && u->base == base && u->segment == seg && u->type == type)
            return (int)i;
    }
    return -1;
}

static uint16_t rid(const pci_dev_t *d) {
    return ((uint16_t)d->bus << 8) | ((uint16_t)d->dev << 3) | d->func;
}

/* DMAR paths traverse a chain of bridges, starting at Start Bus. Endpoint
 * scopes match the final BDF; bridge scopes cover the downstream bus range. */
static int dmar_scope(const uint8_t *p, unsigned n, const pci_dev_t *d) {
    if(n < 6 || ((n - 6) & 1))
        return -EINVAL;
    if(p[0] != 1 && p[0] != 2)
        return 0; /* IOAPIC, HPET, ACPI namespace etc. */
    if(n < 8)
        return -EINVAL;
    uint8_t bus = p[5], dev = 0, fn = 0;
    for(unsigned i = 6; i < n; i += 2) {
        dev = p[i]; fn = p[i + 1];
        if(dev > 31 || fn > 7)
            return -EINVAL;
        if(i + 2 < n) {
            if((pci_config_read8(d->segment, bus, dev, fn, 0xe) & 0x7f) != 1)
                return -EINVAL;
            uint8_t next = pci_config_read8(d->segment, bus, dev, fn, 0x19);
            if(!next || next == bus)
                return -EINVAL;
            bus = next;
        }
    }
    if(p[0] == 1)
        return d->bus == bus && d->dev == dev && d->func == fn;
    if((pci_config_read8(d->segment, bus, dev, fn, 0xe) & 0x7f) != 1)
        return -EINVAL;
    uint8_t sec = pci_config_read8(d->segment, bus, dev, fn, 0x19);
    uint8_t sub = pci_config_read8(d->segment, bus, dev, fn, 0x1a);
    return sec && sec <= sub && d->bus >= sec && d->bus <= sub;
}

/* Return 2 for an explicit match, 1 for a segment catch-all. */
static int intel_match(const uint8_t *p, unsigned len, const pci_dev_t *d) {
    int match = 0;
    for(unsigned off = 16; off < len;) {
        if(len - off < 6 || p[off + 1] < 6 || p[off + 1] > len - off)
            return -EINVAL;
        unsigned n = p[off + 1];
        int r = dmar_scope(p + off, n, d);
        if(r < 0) return r;
        if(r) match = 2;
        off += n;
    }
    return match ? match : ((p[4] & 1) ? 1 : 0);
}

/* Parse common IVHD requester entries, including aliases and ranges. Do not
 * guess the routing if an unknown variable-length descriptor is present. */
static int amd_match(const uint8_t *p, unsigned len, uint16_t id, uint16_t *alias, uint8_t *policy, int *named) {
    unsigned off = p[0] == 0x10 ? 24 : 40;
    int match = 0, range = 0, aliased = 0;
    uint16_t first = 0, target = 0;
    *alias = id;
    *policy = 0;
    *named=0;
    uint8_t range_policy = 0;
    while(off < len) {
        uint8_t type = p[off];
        int n=ivhd_entry_size(p[0],p+off,len-off);
        if(n<0)return n;
        const uint8_t *e = p + off;
        uint16_t dev = u16(e + 1);
        int hit = 0;
        uint16_t a = id;
        uint8_t flags = e[3];
        switch(type) {
        case 0: case 0x40: case 0x48: /* padding, special device */
            break;
        case 1:
            if(!match) { match = 1; *policy = flags; }
            else if(match == 1 && *policy != flags) return -EINVAL;
            break;
        case 2: case 0x46:
            hit = id == dev;
            break;
        case 0xf0:
            /* Named non-PCI ACPI function: remember its RID even when
             * a PCI function happens to have the same numeric address. */
            hit=id==dev;
            if(hit)*named=1;
            break;
        case 0x42:
            hit = id == dev;
            a = u16(e + 5);
            break;
        case 3: case 0x43: case 0x47:
            if(range) return -EINVAL;
            range = 1; first = dev; range_policy = flags;
            aliased = type == 0x43;
            target = aliased ? u16(e + 5) : 0;
            break;
        case 4:
            if(!range || dev < first) return -EINVAL;
            hit = id >= first && id <= dev;
            if(aliased) a = target;
            flags = range_policy;
            range = 0;
            break;
        default:
            return -ENOSYS;
        }
        if(hit) {
            if(match == 2 && (*alias != a || *policy != flags))
                return -EINVAL;
            match = 2; *alias = a; *policy = flags;
        }
        off += n;
    }
    return range ? -EINVAL : match;
}

int iommu_pci_route(uint16_t segment, uint8_t bus, uint8_t dev, uint8_t fn,
                    iommu_route_t *out) {
    if(!out || dev > 31 || fn > 7)
        return -EINVAL;
    if(!iommu_unit_count())
        return -ENOENT;
    const pci_dev_t *d = NULL;
    for(int i = 0; i < pci_count(); i++) {
        pci_dev_t *p = pci_get(i);
        if(p->segment == segment && p->bus == bus && p->dev == dev && p->func == fn) {
            d = p;
            break;
        }
    }
    if(!d)
        return -ENOENT;
    int best = 0, selected = -1, ambiguous = 0;
    uint16_t id = rid(d), selected_alias = id;
    uint8_t selected_policy = 0;
    int selected_named=0;
    for(unsigned k = IOMMU_INTEL; k <= IOMMU_AMD; k++) {
        acpi_table_t *t = acpi_find(k == IOMMU_INTEL ? "DMAR" : "IVRS");
        if(!t || !t->checksum_ok || !t->data || t->length < 48)
            continue;
        for(unsigned off = 48; off < t->length;) {
            const uint8_t *p = t->data + off;
            if(t->length - off < 4) return -EINVAL;
            unsigned type = k == IOMMU_INTEL ? u16(p) : p[0], len = u16(p + 2);
            if(len < 4 || len > t->length - off) return -EINVAL;
            off += len;
            unsigned seg;
            if(k == IOMMU_INTEL && type == 0 && len >= 16)
                seg = u16(p + 6);
            else if(k == IOMMU_AMD && (type == 0x10 || type == 0x11 || type == 0x40) &&
                    len >= (type == 0x10 ? 24u : 40u))
                seg = u16(p + 16);
            else
                continue;
            if(seg != segment)
                continue;
            int index = iommu_route_unit_index((enum iommu_kind)k, u64(p + 8), seg, type);
            if(index < 0)
                continue; /* alternative IVHD version */
            uint16_t alias = id;
            uint8_t policy = 0;
            int named=0;
            int match = k == IOMMU_INTEL ? intel_match(p, len, d) :
                                           amd_match(p, len, id, &alias, &policy, &named);
            if(match < 0)
                return match;
            if(match > best) {
                best = match; selected = index; selected_alias = alias; selected_policy = policy; selected_named=named; ambiguous = 0;
            } else if(match && match == best &&
                      (index != selected || alias != selected_alias || policy != selected_policy || named!=selected_named))
                ambiguous = 1;
        }
    }
    if(ambiguous)
        return -EINVAL;
    if(selected < 0)
        return -ENOENT;
    *out = (iommu_route_t){.unit = (unsigned)selected, .requester = id,
                           .alias = selected_alias, .explicit_scope = best == 2, .firmware_flags = selected_policy,.acpi_named=selected_named};
    return 0;
}

/* Report applicable firmware memory descriptors. An error is not "no
 * reservation": translated attachment must fail closed on malformed scope.
 * This API deliberately does not grant access to a firmware physical range. */
int iommu_pci_reserved(uint16_t segment, uint8_t bus, uint8_t dev, uint8_t fn,
                       iommu_reserved_t *out, unsigned capacity) {
    if((capacity && !out) || dev > 31 || fn > 7)
        return -EINVAL;
    const pci_dev_t *d = NULL;
    for(int i = 0; i < pci_count(); i++) {
        pci_dev_t *p = pci_get(i);
        if(p->segment == segment && p->bus == bus && p->dev == dev && p->func == fn) {
            d = p; break;
        }
    }
    if(!d) return -ENOENT;
    unsigned found = 0;
    for(unsigned k = IOMMU_INTEL; k <= IOMMU_AMD; k++) {
        acpi_table_t *t = acpi_find(k == IOMMU_INTEL ? "DMAR" : "IVRS");
        if(!t) continue;
        if(!t->checksum_ok || !t->data || t->length < 48) return -EINVAL;
        for(unsigned off = 48; off < t->length;) {
            const uint8_t *p = t->data + off;
            if(t->length - off < 4) return -EINVAL;
            unsigned type = k == IOMMU_INTEL ? u16(p) : p[0], len = u16(p + 2);
            if(len < 4 || len > t->length - off) return -EINVAL;
            off += len;
            uint64_t base, last;
            unsigned flags;
            if(k == IOMMU_INTEL) {
                if(type != 1) continue;
                if(len < 32) return -EINVAL;
                if(u16(p + 6) != segment) continue;
                base = u64(p + 8); last = u64(p + 16);
                if(base > last || (base & 4095) || (last & 4095) != 4095)
                    return -EINVAL;
                int match = 0;
                for(unsigned s = 24; s < len;) {
                    if(len - s < 6 || p[s+1] < 6 || p[s+1] > len - s)
                        return -EINVAL;
                    if(p[s] != 1 && p[s] != 2) return -ENOSYS;
                    int r = dmar_scope(p + s, p[s+1], d);
                    if(r < 0) return r;
                    if(r) match = 1;
                    s += p[s+1];
                }
                if(!match) continue;
                flags = IOMMU_RESERVED_UNITY | IOMMU_RESERVED_READ | IOMMU_RESERVED_WRITE;
            } else {
                if(type < 0x20 || type > 0x22) continue;
                if(len < 32) return -EINVAL;
                /* Honor the IVMD PCI segment (zero on older IVRS tables).
                 * Keep alias coverage within the same segment. */
                if(u16(p+8)!=segment)continue;
                uint16_t id = rid(d), first = u16(p+4), end = u16(p+6);
                iommu_route_t r;
                int known = !iommu_pci_route(segment,bus,dev,fn,&r);
                if(type == 0x22 && first > end) return -EINVAL;
                if(type == 0x21 && id != first && known && r.alias != first) continue;
                if(type == 0x22 && (id < first || id > end) && known &&
                   (r.alias < first || r.alias > end)) continue;
                base = u64(p+16);
                uint64_t size = u64(p+24);
                if(!size || size-1 > ~0ULL-base) return -EINVAL;
                last = base + size - 1;
                flags = p[1]; /* preserve unknown bits so bind fails closed */
            }
            unsigned evidence=last==~0ULL?BOOT_DMA_INVALID:boot_memory_dma_evidence(base,last-base+1);
            if(found < capacity)
                out[found] = (iommu_reserved_t){.base=base,.last=last,.flags=flags,.kind=k,.evidence=evidence};
            found++;
        }
    }
    return (int)found;
}
