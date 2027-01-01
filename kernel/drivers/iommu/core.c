/* ACPI IOMMU inventory. Never infer DMA isolation from table presence. */
#include <boot_info.h>
#include <drivers/acpi.h>
#include <drivers/iommu.h>
#include <kmsg.h>
#include <proc/proc.h>
#include <proc/waitq.h>
#include <drivers/pci.h>
#include <arch/x86_64/apic.h>
#include <arch/x86_64/clock.h>
#include <shared/string.h>
#include "ivmd_policy.h"

static iommu_unit_t units[IOMMU_MAX_UNITS];
static unsigned count;
static unsigned reserved_blocks, incompatible_ivmd;
static unsigned startup_blockers;
static unsigned ivinfo_low;
static int translate_requested;


void iommu_vtd_probe(iommu_unit_t *u, unsigned index, int enable, int translated);
void iommu_amd_probe(iommu_unit_t *u, unsigned index, int enable);
void iommu_amd_poll(void);
void iommu_vtd_poll(void);

static uint16_t le16(const uint8_t *p) {
    return (uint16_t)p[0] | (uint16_t)p[1] << 8;
}
static uint64_t le64(const uint8_t *p) {
    uint64_t v = 0;
    for(unsigned i = 0; i < 8; i++)
        v |= (uint64_t)p[i] << (i * 8);
    return v;
}

/* Coalesce alternative IVHD descriptions of the same IOMMU. */
static int add(enum iommu_kind kind, uint64_t base, uint16_t seg,
               uint16_t rid, uint8_t type, uint8_t flags, uint8_t host_disabled) {
    if(!base || (base & 4095) || base >= (1ULL << 52))
        return -1;
    for(unsigned i = 0; i < count; i++) {
        iommu_unit_t *u = &units[i];
        if(u->kind != kind)
            continue;
        if(u->base != base && (kind != IOMMU_AMD || u->segment != seg || u->requester != rid))
            continue;
        if(u->base != base || u->segment != seg || u->requester != rid || kind == IOMMU_INTEL)
            return -1;
        if(type > u->type) {
            u->type = type;
            u->flags = flags;
            u->host_disabled = host_disabled;
        }
        return 0;
    }
    if(count == IOMMU_MAX_UNITS)
        return -1;
    units[count++] = (iommu_unit_t){
        .kind = kind, .format=kind==IOMMU_AMD?IOMMU_FMT_AMD_V1:IOMMU_FMT_VTD_SL,
        .base = base, .segment = seg, .requester = rid,
        .type = type, .flags = flags, .host_disabled = host_disabled
    };
    return 0;
}

/* Both tables have a 48-byte fixed header. Unknown blocks are skipped only
 * after validating their length. Requester and reserved scopes are resolved separately. */
static int parse(const acpi_table_t *t, enum iommu_kind kind) {
    if(!t->checksum_ok || !t->data || t->length < 48)
        return -1;
    for(uint32_t off = 48; off < t->length;) {
        const uint8_t *p = t->data + off;
        if(t->length - off < 4)
            return -1;
        unsigned type = kind == IOMMU_INTEL ? le16(p) : p[0];
        unsigned len = le16(p + 2);
        if(len < 4 || len > t->length - off)
            return -1;
        if(kind == IOMMU_INTEL) {
            if(type == 0) { /* DRHD */
                if(len < 16 || add(kind, le64(p + 8), le16(p + 6), 0, 0, p[4], 0))
                    return -1;
            } else if(type == 1) { /* RMRR */
                if(len < 24 || le64(p + 8) > le64(p + 16))
                    return -1;
                reserved_blocks++;
            }
        } else if(type == 0x10 || type == 0x11 || type == 0x40) {
            if(len < (type == 0x10 ? 24u : 40u) ||
               add(kind, le64(p + 8), le16(p + 16), le16(p + 4), type, p[1], type != 0x10 && (p[20] & 1)))
                return -1;
        } else if(type >= 0x20 && type <= 0x22) { /* IVMD */
            if(len < 32)
                return -1;
            reserved_blocks++;
            uint64_t base=le64(p+16), size=le64(p+24);
            unsigned compatible=ivmd_identity_compatible(type,p[1],le16(p+4),le16(p+6),base,size);
            if(!compatible)incompatible_ivmd++;
            printk(KERN_INFO "iommu: IVMD type=0x%x flags=0x%x first=%04x aux=%04x seg=%u base=0x%lx size=0x%lx identity-compatible=%u\n",
                   type,(unsigned)p[1],(unsigned)le16(p+4),(unsigned)le16(p+6),
                   (unsigned)le16(p+8),base,size,compatible);
        }
        off += len;
    }
    return 0;
}

unsigned iommu_unit_count(void) { return count; }
const iommu_unit_t *iommu_unit_get(unsigned i) { return i < count ? &units[i] : NULL; }

/* The legacy AMD backend owns a full DTE array per unit. Until a shared
 * segment table and cross-unit invalidation exist, only enable AMD hardware
 * when each segment is described by exactly one unit. */
static int amd_segments_distinct(void) {
    for(unsigned i=0;i<count;i++)
        for(unsigned j=i+1;j<count;j++)
            if(units[i].kind==IOMMU_AMD && units[j].kind==IOMMU_AMD &&
               units[i].segment==units[j].segment)
                return 0;
    return 1;
}

/* Stop existing endpoint DMA before replacing any translation table.
 * Bridges retain forwarding; host bridges and the remapper itself are
 * platform control functions, not ordinary DMA clients. */
static int quiesce_boot_endpoints(void){
    int failed=0;
    for(int i=0;i<pci_count();i++){
        pci_dev_t *d=pci_get(i);
        if(d->header_type || (d->class_code==6 && d->subclass==0) ||
           (d->class_code==8 && d->subclass==6))continue;
        if(pci_disable_busmaster(d))goto blocked;
        uint16_t cap=pci_find_cap(d,0x10);
        if(cap){
            unsigned n=0;
            for(;n<100;n++){
                uint16_t s=pci_config_read16(d->segment,d->bus,d->dev,d->func,cap+10);
                if(s!=0xffff && !(s&(1U<<5)))break;
                mdelay(1);
            }
            if(n==100)goto blocked;
        }
        continue;
blocked:
        failed=1;d->driver="dma-quarantine";
        printk(KERN_ERR "iommu: PCI endpoint quiesce failed %04x:%02x:%02x.%x\n",
            d->segment,d->bus,d->dev,d->func);
    }
    return failed;
}
void iommu_init(void) {
    printk(KERN_INFO "iommu: checking boot PCI DMA quiescence\n");
    if(quiesce_boot_endpoints())startup_blockers|=IOMMU_START_QUIESCE;
    printk(KERN_INFO "iommu: boot PCI quiescence complete blockers=0x%x\n",startup_blockers);
    char mode[16] = {0};
    cmdline_get("iommu", mode, sizeof(mode));
    if(!strcmp(mode,"off")){
        startup_blockers|=IOMMU_START_PROBE;
        printk(KERN_WARNING "iommu: diagnostic off; endpoint DMA remains disabled\n");
        return;
    }
    /* Normal boot owns supported remappers and enables every supported
     * mechanism. Only the recovery switches suppress hardware changes.
     * Historical mode strings are compatibility aliases, not feature gates. */
    int enable=strcmp(mode,"probe")!=0;
    if(mode[0] && strcmp(mode,"auto") && strcmp(mode,"probe"))
        printk(KERN_NOTICE "iommu: legacy mode '%s' treated as auto\n",mode);
    translate_requested=enable;

    acpi_table_t *dmar = acpi_find("DMAR"), *ivrs = acpi_find("IVRS");
    if((dmar && parse(dmar, IOMMU_INTEL)) || (ivrs && parse(ivrs, IOMMU_AMD))) {
        count = reserved_blocks = 0;
        printk(KERN_WARNING "iommu: invalid or oversized firmware inventory; no hardware changes\n");
        return;
    }
    if(!count) {
        printk(KERN_DEBUG "iommu: no remapping hardware described\n");
        return;
    }
    /* Default-deny translation also honors the firmware protection request. */
    ivinfo_low=ivrs?(unsigned)ivrs->data[36]:0U;
    if(!enable)startup_blockers|=IOMMU_START_PROBE;
    if(dmar&&ivrs)startup_blockers|=IOMMU_START_MIXED;
    if(ivrs){
        if(!amd_segments_distinct())startup_blockers|=IOMMU_START_SHARED_SEGMENT;
        if(incompatible_ivmd)startup_blockers|=IOMMU_START_IVMD;
    }
    if((ivinfo_low&2) || (dmar&&(dmar->data[37]&4)))
        printk(KERN_INFO "iommu: firmware requests DMA protection; default-deny policy selected\n");
    if(startup_blockers){
        printk(KERN_WARNING "iommu: startup blockers=0x%x IVMD=%u incompatible=%u IVinfo=0x%x; probing only\n",
               startup_blockers,reserved_blocks,incompatible_ivmd,ivinfo_low);
        enable=0;
    }else if(ivrs&&reserved_blocks){
        printk(KERN_INFO "iommu: %u supported IVMD ranges; enforce per-requester reservations on domain bind\n",reserved_blocks);
    }
    for(unsigned i = 0; i < count; i++) {
        iommu_unit_t *u = &units[i];
        if(u->kind == IOMMU_INTEL)
            iommu_vtd_probe(u, i, enable, translate_requested);
        else
            iommu_amd_probe(u, i, enable);
        printk(KERN_INFO "iommu: %s seg=%u base=0x%lx rid=%04x state=%u cap=0x%lx ecap=0x%lx\n",
               u->kind == IOMMU_INTEL ? "VT-d" : "AMD-Vi", (unsigned)u->segment,
               u->base, (unsigned)u->requester, (unsigned)u->state, u->cap, u->ecap);
    }
    iommu_irq_sources_init();
    iommu_groups_init();
    if(enable && dmar && !ivrs && (dmar->data[37]&1) &&
       !apic_is_x2apic() && iommu_irq_sources_valid()) {
        /* Only xAPIC compatibility mode: IOAPIC/HPET are still direct. */
        for(unsigned i=0;i<count;i++) {
            if(units[i].state!=IOMMU_TRANSLATING) continue;
            int err=iommu_vtd_ir_start(i);
            if(err) printk(KERN_WARNING "iommu: VT-d IR unit=%u result=%d\n",i,err);
            else printk(KERN_INFO "iommu: VT-d IR enabled unit=%u\n",i);
        }
    } else if(enable && dmar)
        printk(KERN_WARNING "iommu: legacy interrupt remapping prerequisites not met\n");
    unsigned routed = 0;
    for(int i = 0; i < pci_count(); i++) {
        pci_dev_t *d = pci_get(i);
        iommu_route_t r;
        if(!iommu_pci_route(d->segment, d->bus, d->dev, d->func, &r)) {
            routed++;
            printk(KERN_DEBUG "iommu: PCI %04x:%04x -> unit %u alias=%04x\n",
                   (unsigned)d->segment, (unsigned)r.requester, r.unit, (unsigned)r.alias);
        }
    }
    printk(KERN_INFO "iommu: %u/%u enumerated PCI functions routed by firmware scopes\n",
           routed, (unsigned)pci_count());
    printk(KERN_NOTICE "iommu: %u units, %u reserved-memory descriptors; DMA requires a live domain\n",
           count, reserved_blocks);
}

void iommu_poll_events(void) { iommu_amd_poll(); iommu_vtd_poll(); }

static void iommu_event_main(void) {
    for(;;) {
        iommu_poll_events();
        sleep_ms(100);
    }
}

void iommu_start(void) {
    for(unsigned i = 0; i < count; i++)
        if(units[i].state == IOMMU_TRANSLATING) {
            start_kernel_proc("iommu", &iommu_event_main);
            return;
        }
}

/* AMD supports independently described PCI segments, not shared segment
 * tables. Only identity-compatible IVMD may coexist with default bypass. */
unsigned iommu_startup_blockers(void){return startup_blockers;}
unsigned iommu_ivinfo_low(void){return ivinfo_low;}
unsigned iommu_incompatible_ivmd_count(void){return incompatible_ivmd;}
int iommu_translation_requested(void) { return translate_requested; }
int iommu_reserved_requested(void) { return translate_requested; }
int iommu_translation_unit_available(unsigned index) {
    const iommu_unit_t *u = iommu_unit_get(index);
    if(!translate_requested || !u || u->state != IOMMU_TRANSLATING)
        return 0;
    if(u->kind == IOMMU_INTEL)
        return 1;
    return amd_segments_distinct() && !incompatible_ivmd && !u->host_disabled &&
           ((u->ecap >> 10) & 3) != 3;
}
int iommu_translation_available(void) {
    for(unsigned i = 0; i < count; i++)
        if(iommu_translation_unit_available(i)) return 1;
    return 0;
}
