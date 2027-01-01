/* Firmware interrupt-source inventory for future interrupt remapping.
 * DMAR explicit IOAPIC/HPET scopes and IVHD special-device entries are
 * authoritative; do not assume their source IDs appear as PCI functions.
 */
#include <drivers/iommu.h>
#include <drivers/acpi.h>
#include <drivers/pci.h>
#include <shared/errno.h>
#include "ivhd_entry.h"
#include <kmsg.h>

#define MAX_IRQ_SOURCES 64
static iommu_irq_source_t sources[MAX_IRQ_SOURCES];
static unsigned count;
static int valid;
int iommu_route_unit_index(enum iommu_kind kind, uint64_t base, uint16_t seg, unsigned type);

static uint16_t le16(const uint8_t *p) { return p[0] | (uint16_t)p[1]<<8; }
static uint64_t le64(const uint8_t *p) {
    uint64_t v=0;
    for(unsigned i=0;i<8;i++) v|=(uint64_t)p[i]<<(8*i);
    return v;
}
static int add(iommu_irq_source_t s) {
    for(unsigned i=0;i<count;i++) {
        const iommu_irq_source_t *p=&sources[i];
        if(p->kind!=s.kind || p->handle!=s.handle) continue;
        if(p->unit==s.unit && p->segment==s.segment &&
           p->requester==s.requester && p->firmware_flags==s.firmware_flags)
            return 0;
        return -EINVAL; /* ambiguous handle */
    }
    if(count==MAX_IRQ_SOURCES) return -ENOSPC;
    sources[count++]=s;
    return 0;
}

/* The final path element need not be PCI-discoverable; only intermediate
 * bridge functions have to exist. Detect cycles and malformed paths. */
static int dmar_sid(uint16_t seg,const uint8_t *p,unsigned len,uint16_t *sid) {
    if(len<8 || ((len-6)&1)) return -EINVAL;
    uint8_t bus=p[5], seen[32]={0};
    for(unsigned i=6;i<len;i+=2) {
        unsigned dev=p[i],fn=p[i+1];
        if(dev>31 || fn>7 || (seen[bus/8]&(1u<<(bus%8)))) return -EINVAL;
        seen[bus/8]|=1u<<(bus%8);
        if(i+2==len) {
            *sid=((uint16_t)bus<<8)|(dev<<3)|fn;
            return 0;
        }
        if((pci_config_read8(seg,bus,dev,fn,0xe)&0x7f)!=1) return -EINVAL;
        uint8_t sec=pci_config_read8(seg,bus,dev,fn,0x19);
        uint8_t sub=pci_config_read8(seg,bus,dev,fn,0x1a);
        if(!sec || sec>sub) return -EINVAL;
        bus=sec;
    }
    return -EINVAL;
}
static int parse_intel(const uint8_t *p,unsigned len,unsigned unit,uint16_t seg) {
    for(unsigned off=16;off<len;) {
        if(len-off<6 || p[off+1]<6 || p[off+1]>len-off) return -EINVAL;
        const uint8_t *s=p+off;
        unsigned n=s[1];
        off+=n;
        if(s[0]!=3 && s[0]!=4) continue;
        uint16_t sid;
        int r=dmar_sid(seg,s,n,&sid);
        if(r) return r;
        r=add((iommu_irq_source_t){.unit=unit,.segment=seg,.requester=sid,
              .kind=s[0]==3?IOMMU_IRQ_IOAPIC:IOMMU_IRQ_HPET,.handle=s[4]});
        if(r) return r;
    }
    return 0;
}
static int parse_amd(const uint8_t *p,unsigned len,unsigned unit,uint16_t seg) {
    for(unsigned off=p[0]==0x10?24:40;off<len;) {
        const uint8_t *s=p+off;
        unsigned type=s[0];
        int n=ivhd_entry_size(p[0],s,len-off);
        if(n<0)return n;
        off+=(unsigned)n;
        if(type!=0x48) continue;
        if(s[7]!=1 && s[7]!=2) return -ENOSYS;
        int r=add((iommu_irq_source_t){.unit=unit,.segment=seg,.requester=le16(s+5),
                  .kind=s[7],.handle=s[4],.firmware_flags=s[3]});
        if(r) return r;
    }
    return 0;
}
static int parse(const acpi_table_t *t,enum iommu_kind kind) {
    if(!t) return 0;
    if(!t->checksum_ok || !t->data || t->length<48) return -EINVAL;
    for(unsigned off=48;off<t->length;) {
        const uint8_t *p=t->data+off;
        if(t->length-off<4) return -EINVAL;
        unsigned type=kind==IOMMU_INTEL?le16(p):p[0],len=le16(p+2);
        if(len<4 || len>t->length-off) return -EINVAL;
        off+=len;
        uint16_t seg;
        if(kind==IOMMU_INTEL && type==0) {
            if(len<16) return -EINVAL;
            seg=le16(p+6);
        } else if(kind==IOMMU_AMD && (type==0x10 || type==0x11 || type==0x40)) {
            if(len<(type==0x10?24u:40u)) return -EINVAL;
            seg=le16(p+16);
        } else continue;
        int index=iommu_route_unit_index(kind,le64(p+8),seg,type);
        if(index<0) continue; /* superseded alternative IVHD */
        int err=kind==IOMMU_INTEL?parse_intel(p,len,index,seg):parse_amd(p,len,index,seg);
        if(err) return err;
    }
    return 0;
}
void iommu_irq_sources_init(void) {
    count=0;
    valid=0;
    if(parse(acpi_find("DMAR"),IOMMU_INTEL) || parse(acpi_find("IVRS"),IOMMU_AMD)) {
        count=0;
        printk(KERN_WARNING "iommu: incomplete or ambiguous interrupt source inventory\n");
        return;
    }
    valid=1;
    for(unsigned i=0;i<count;i++) {
        const iommu_irq_source_t *s=&sources[i];
        printk(KERN_INFO "iommu: %s %u seg=%u sid=%04x unit=%u\n",
               s->kind==IOMMU_IRQ_IOAPIC?"IOAPIC":"HPET",(unsigned)s->handle,
               (unsigned)s->segment,(unsigned)s->requester,s->unit);
    }
    acpi_info_t *a=acpi_get_info();
    for(int i=0;i<a->nioapic;i++) {
        iommu_irq_source_t s;
        if(iommu_irq_source_find(IOMMU_IRQ_IOAPIC,a->ioapic_id[i],&s))
            printk(KERN_DEBUG "iommu: IOAPIC %u has no explicit remapping source\n",
                   (unsigned)a->ioapic_id[i]);
    }
}
int iommu_irq_sources_valid(void) { return valid; }
unsigned iommu_irq_source_count(void) { return count; }
const iommu_irq_source_t *iommu_irq_source_get(unsigned i) { return i<count?&sources[i]:NULL; }
int iommu_irq_source_find(unsigned kind,unsigned handle,iommu_irq_source_t *out) {
    if(!out || !valid) return -EINVAL;
    for(unsigned i=0;i<count;i++)
        if(sources[i].kind==kind && sources[i].handle==handle) {
            *out=sources[i]; return 0;
        }
    return -ENOENT;
}
int iommu_irq_requester_reserved(uint16_t seg,uint16_t sid) {
    if(!valid) return -EINVAL;
    for(unsigned i=0;i<count;i++)
        if(sources[i].segment==seg && sources[i].requester==sid) return 1;
    return 0;
}
