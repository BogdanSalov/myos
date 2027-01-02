/* Four-level I/O page tables. The owner serializes operations and passes
 * owned PMM frames. Experimental live domains use distinct hardware IDs.
 * On invalidation failure, keep every exposed frame and table pinned. */
#include <drivers/iommu.h>
#include <drivers/acpi.h>
#include <drivers/pci.h>
#include <boot_info.h>
#include <mm/mm.h>
#include <mm/kheap.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <proc/mutex.h>
#include <kmsg.h>

#define IOVA_LIMIT (1ULL << 48)
#define PA_MASK 0x000ffffffffff000ULL
#define VTD_LARGE (1ULL << 7)
#define AMD_R (1ULL << 61)
#define AMD_W (1ULL << 62)
/* Force coherent: a device that asks for no snooping (GPU, sound) would read
 * around the caches, and nothing here flushes them for DMA. */
#define AMD_FC (1ULL << 60)
#define MSI_WINDOW 0xfee00000ULL
#define MSI_WINDOW_END 0xfef00000ULL
#define IOVA_FIRST 0x100000ULL
#define RESERVED_PAGES_MAX 262144u /* 1 GiB per domain */

typedef struct mapping {
    uint64_t iova, size;
    unsigned permanent; /* firmware identity mapping, no PMM ownership */
    struct mapping *next;
} mapping_t;

struct iommu_domain {
    enum iommu_kind kind;
    uint64_t root;
    mapping_t *maps;
    int bound, poisoned;
    uint64_t reserved_pages;
    unsigned large_levels; /* bit indexed by page-table level */
    uint64_t large_2m, large_1g;
    unsigned did;
    struct iommu_domain *owner_next;
    iommu_route_t route;
};

static mutex_t remap_lock = MUTEX_INIT;
/* Allocate IDs from the actual hardware capacity, capped by the 16-bit
 * legacy context format. Keep only live owners in memory. */
static iommu_domain_t *owners[IOMMU_MAX_UNITS];
static unsigned did_limit(const iommu_unit_t *u) {
    if(u->kind==IOMMU_AMD) return 65536;
    unsigned nd=u->cap&7;
    return nd>=6?65536u:1u<<(4+2*nd);
}
static int remapper_failed[IOMMU_MAX_UNITS];
/* Lock-free event-side fault history, indexed by hardware requester.
 * Never walk mutable domain lists from an event IRQ/spinlock context.
 * A refused access did nothing; the driver of the device sees its own error,
 * and a stray prefetch must not take the disk of the system away. Only tables
 * the hardware can't use end a domain. Both are forgotten when a new domain
 * is attached. */
typedef uint64_t requester_bits_t[IOMMU_MAX_UNITS][65536/64];
static requester_bits_t requester_faults, requester_broken;
static int requester_bit(requester_bits_t bits,unsigned unit,uint16_t rid) {
    return !!(__atomic_load_n(&bits[unit][rid>>6],__ATOMIC_ACQUIRE)&(1ULL<<(rid&63)));
}
static void requester_forget(unsigned unit,uint16_t rid) {
    __atomic_fetch_and(&requester_faults[unit][rid>>6],~(1ULL<<(rid&63)),__ATOMIC_RELEASE);
    __atomic_fetch_and(&requester_broken[unit][rid>>6],~(1ULL<<(rid&63)),__ATOMIC_RELEASE);
}
static iommu_stats_t counters[IOMMU_MAX_UNITS];
int iommu_vtd_context(unsigned index, uint16_t rid, uint64_t root, unsigned did, int change);
int iommu_amd_context(unsigned index, uint16_t rid, uint64_t root, unsigned did, unsigned flags, int change);
int iommu_amd_status(unsigned index);

static int update(iommu_domain_t *d, uint64_t root, int change) {
    int err = d->kind == IOMMU_AMD ? iommu_amd_context(d->route.unit, d->route.requester, root, d->did, d->route.firmware_flags, change) :
                                 iommu_vtd_context(d->route.unit, d->route.requester, root, d->did, change);
    __atomic_add_fetch(&counters[d->route.unit].invalidations, 1, __ATOMIC_RELAXED);
    if(err) __atomic_add_fetch(&counters[d->route.unit].failures, 1, __ATOMIC_RELAXED);
    return err;
}

void iommu_domain_quarantine(iommu_domain_t *d) {
    if(d && !d->poisoned) {
        d->poisoned = 1;
        printk(KERN_ERR "iommu: domain quarantined; DMA pages remain pinned\n");
    }
}
int iommu_domain_healthy(const iommu_domain_t *d) {
    return d && !d->poisoned && (!d->bound ||
        (!__atomic_load_n(&remapper_failed[d->route.unit],__ATOMIC_ACQUIRE) &&
         !requester_bit(requester_broken,d->route.unit,d->route.requester) &&
         (d->kind==IOMMU_INTEL ? iommu_vtd_qi_status(d->route.unit)>=0 :
                                 iommu_amd_status(d->route.unit)>=0)));
}

int iommu_domain_faulted(const iommu_domain_t *d) {
    return d && d->bound && (requester_bit(requester_faults,d->route.unit,d->route.requester) ||
                             requester_bit(requester_broken,d->route.unit,d->route.requester));
}

static int install_reserved(iommu_domain_t *d,const iommu_route_t *r,int trusted);

static int sync_domain(iommu_domain_t *d) {
    if(!iommu_domain_healthy(d)) return -EIO;
    if(!d->bound) return 0;
    mutex_lock(&remap_lock);
    int err = __atomic_load_n(&remapper_failed[d->route.unit], __ATOMIC_ACQUIRE) ? -EIO : update(d, d->root, 0);
    if(err) {
        __atomic_store_n(&remapper_failed[d->route.unit], 1, __ATOMIC_RELEASE);
        iommu_domain_quarantine(d);
    }
    mutex_unlock(&remap_lock);
    return err;
}

static int bind(iommu_domain_t *d, const iommu_route_t *r, int trusted) {
    if(!d || !r || d->bound || d->poisoned || d->maps || !iommu_translation_unit_available(r->unit))
        return -EINVAL;
    const iommu_unit_t *u = iommu_unit_get(r->unit);
    if(!u || u->kind != d->kind || r->requester != r->alias || r->acpi_named)
        return -EINVAL;
    /* Intel CAP.SLLPS bits 34/35 advertise 2 MiB / 1 GiB second-level
     * leaves. AMD legacy host translation supports the default page size
     * of each level (NextLevel=0); restrict it to 2 MiB and 1 GiB. */
    d->large_levels = u->kind==IOMMU_INTEL ? (unsigned)((u->cap>>34)&3)<<2 : (1u<<2)|(1u<<3);
    int prepared = install_reserved(d,r,trusted);
    if(prepared) return prepared;
    /* What the log still has is about the time before this domain */
    iommu_poll_events();
    mutex_lock(&remap_lock);
    if(__atomic_load_n(&remapper_failed[r->unit], __ATOMIC_ACQUIRE) ||
       (u->kind==IOMMU_AMD && iommu_amd_status(r->unit)<0)) {
        mutex_unlock(&remap_lock); return -EIO;
    }
    unsigned did=2, limit=did_limit(u);
    for(iommu_domain_t *o=owners[r->unit];o;o=o->owner_next) {
        if(o->route.requester==r->requester) {
            mutex_unlock(&remap_lock); return -EBUSY;
        }
    }
    iommu_domain_t **slot=&owners[r->unit];
    while(*slot && (*slot)->did==did) {
        did++;
        slot=&(*slot)->owner_next;
    }
    if(did>=limit) { mutex_unlock(&remap_lock); return -ENOSPC; }
    d->route = *r;
    d->did = did;
    d->bound = 1;
    d->owner_next=*slot;
    *slot=d;
    requester_forget(r->unit,r->requester);
    int err = update(d, d->root, 1);
    if(!err && !iommu_domain_healthy(d))err=-EIO;
    if(err) {
        __atomic_store_n(&remapper_failed[d->route.unit], 1, __ATOMIC_RELEASE);
        iommu_domain_quarantine(d); /* may have published root */
    }
    mutex_unlock(&remap_lock);
    return err;
}

int iommu_domain_bind(iommu_domain_t *d, const iommu_route_t *r) { return bind(d,r,0); }
int iommu_domain_bind_trusted(iommu_domain_t *d, const iommu_route_t *r) { return bind(d,r,1); }

static void disown(iommu_domain_t *d) {
    iommu_domain_t **slot=&owners[d->route.unit];
    while(*slot && *slot!=d) slot=&(*slot)->owner_next;
    if(*slot) *slot=d->owner_next;
    d->owner_next=NULL; d->bound=0; d->did=0;
}

int iommu_domain_abandon(iommu_domain_t *d) {
    if(!d || !d->bound) return -EINVAL;
    mutex_lock(&remap_lock);
    int err = __atomic_load_n(&remapper_failed[d->route.unit], __ATOMIC_ACQUIRE) ? -EIO : update(d, 0, 1);
    if(err) __atomic_store_n(&remapper_failed[d->route.unit], 1, __ATOMIC_RELEASE);
    else disown(d);
    d->poisoned = 1;
    mutex_unlock(&remap_lock);
    return err;
}

int iommu_domain_unbind(iommu_domain_t *d) {
    if(!d || d->poisoned || !d->bound) return -EBUSY;
    for(mapping_t *m=d->maps;m;m=m->next) if(!m->permanent) return -EBUSY;
    mutex_lock(&remap_lock);
    int err = __atomic_load_n(&remapper_failed[d->route.unit], __ATOMIC_ACQUIRE) ? -EIO : update(d, 0, 1);
    if(err) {
        __atomic_store_n(&remapper_failed[d->route.unit], 1, __ATOMIC_RELEASE);
        iommu_domain_quarantine(d);
    } else
        disown(d);
    mutex_unlock(&remap_lock);
    return err;
}

static uint64_t table_alloc(void) {
    void *p = pmm_malloc();
    if(p)
        memset(PHYS_TO_VIRT(p), 0, PAGE_SIZE);
    return (uint64_t)p;
}

static uint64_t present(const iommu_domain_t *d, uint64_t e) {
    return e & (d->kind == IOMMU_AMD ? 1ULL : 3ULL);
}

static uint64_t level_size(unsigned level) {
    return 1ULL << (12+9*(level-1));
}

static int terminal(const iommu_domain_t *d,uint64_t entry,unsigned level) {
    return level==1 || (entry && (d->kind==IOMMU_INTEL ?
        !!(entry&VTD_LARGE) : !(entry&(7ULL<<9))));
}

/* Return an entry at exactly the requested level. Never walk through
 * a superpage as though its mapped data were a page table. */
static uint64_t *entry_at(iommu_domain_t *d,uint64_t addr,unsigned target,int create) {
    uint64_t *t=PHYS_TO_VIRT(d->root);
    for(unsigned level=4;level>=target;level--) {
        unsigned shift=12+9*(level-1);
        uint64_t *e=&t[(addr>>shift)&511];
        if(level==target) return e;
        if(terminal(d,*e,level)) return NULL;
        if(!present(d,*e)) {
            if(!create || *e) return NULL;
            uint64_t pa=table_alloc();
            if(!pa) return NULL;
            *e=pa | (d->kind==IOMMU_AMD ?
                AMD_R|AMD_W|((uint64_t)(level-1)<<9)|1ULL : 3ULL);
        }
        t=PHYS_TO_VIRT(*e&PA_MASK);
    }
    return NULL;
}

/* Also locate invalidated leaves during the second phase of unmap.
 * Their physical address and superpage bit remain until completion. */
static uint64_t *find_leaf(iommu_domain_t *d,uint64_t addr,unsigned *found) {
    uint64_t *t=PHYS_TO_VIRT(d->root);
    for(unsigned level=4;level;level--) {
        uint64_t *e=&t[(addr>>(12+9*(level-1)))&511];
        if(!*e) return NULL;
        if(terminal(d,*e,level)) { *found=level; return e; }
        if(!present(d,*e)) return NULL;
        t=PHYS_TO_VIRT(*e&PA_MASK);
    }
    return NULL;
}

static void large_count(iommu_domain_t *d,unsigned level,int add) {
    uint64_t *n=level==2?&d->large_2m:level==3?&d->large_1g:NULL;
    if(n) {
        if(add) __atomic_add_fetch(n,1,__ATOMIC_RELAXED);
        else __atomic_sub_fetch(n,1,__ATOMIC_RELAXED);
    }
}

/* Reclaim empty intermediate tables on rollback and unmap. */
static int prune(iommu_domain_t *d, uint64_t pa, unsigned level) {
    uint64_t *t = PHYS_TO_VIRT(pa);
    int empty = 1;
    for(unsigned i = 0; i < 512; i++) {
        if(!present(d, t[i]))
            continue;
        if(!terminal(d,t[i],level) && prune(d, t[i] & PA_MASK, level - 1)) {
            pmm_free((void *)(t[i] & PA_MASK));
            t[i] = 0;
        } else
            empty = 0;
    }
    return empty;
}

iommu_domain_t *iommu_domain_create(enum iommu_kind kind) {
    if(kind != IOMMU_AMD && kind != IOMMU_INTEL)
        return NULL;
    iommu_domain_t *d = kmalloc(sizeof(*d));
    if(!d)
        return NULL;
    *d = (iommu_domain_t){.kind = kind, .root = table_alloc()};
    if(!d->root) {
        kfree(d);
        return NULL;
    }
    return d;
}

/* Retain the physical address in non-present entries until hardware
 * acknowledges invalidation. On error neither frames nor IOVA are reused.
 * Live intermediate tables are retained until the context is detached. */
static int clear_pages(iommu_domain_t *d,uint64_t start,uint64_t size,int permanent) {
    if(!iommu_domain_healthy(d)) return -EIO;
    /* Exact mapping intervals must contain whole leaves. Validate the walk
     * before changing any hardware-visible entry. */
    for(uint64_t off=0;off<size;) {
        unsigned level;
        uint64_t *e=find_leaf(d,start+off,&level);
        if(!e || !present(d,*e) || ((start+off)&(level_size(level)-1)) ||
           level_size(level)>size-off) {
            iommu_domain_quarantine(d);
            return -EIO;
        }
        off+=level_size(level);
    }
    for(uint64_t off=0;off<size;) {
        unsigned level;
        uint64_t *e=find_leaf(d,start+off,&level);
        *e &= PA_MASK | (d->kind==IOMMU_INTEL?VTD_LARGE:0);
        off+=level_size(level);
    }
    if(sync_domain(d)) return -EIO;
    for(uint64_t off=0;off<size;) {
        unsigned level;
        uint64_t *e=find_leaf(d,start+off,&level);
        uint64_t pa=*e&PA_MASK, span=level_size(level);
        *e=0;
        large_count(d,level,0);
        if(!permanent)
            pmm_free_range((void *)pa,(uint32_t)(span/PAGE_SIZE));
        off+=span;
    }
    if(!d->bound) prune(d,d->root,4);
    return 0;
}

void iommu_domain_destroy(iommu_domain_t *d) {
    if(!d || d->bound || d->poisoned)
        return;
    while(d->maps) {
        mapping_t *m = d->maps;
        d->maps = m->next;
        if(clear_pages(d,m->iova,m->size,m->permanent)) {
            d->maps=m;
            return;
        }
        kfree(m);
    }
    prune(d, d->root, 4);
    pmm_free((void *)d->root);
    kfree(d);
}

static int range_ok(uint64_t start, uint64_t len, uint64_t limit) {
    return len && !((start | len) & (PAGE_SIZE - 1)) &&
           start >= PAGE_SIZE && start < limit && len <= limit - start;
}

/* Where ordinary addresses below 4 GiB end: an address in a memory window of a
 * PCI bridge never reaches the IOMMU when a device behind that bridge uses it,
 * and 0xfee00000 is an interrupt. The first megabyte is left out for the same
 * reason (IOVA_FIRST): a bridge with the VGA card claims 0xa0000-0xbffff. */
static uint64_t iova_low_end(void) {
    static uint64_t cached;
    uint64_t end=__atomic_load_n(&cached,__ATOMIC_RELAXED);
    if(end) return end;
    end=MSI_WINDOW;
    for(int i=0;i<pci_count();i++) {
        const pci_dev_t *p=pci_get(i);
        for(int j=0;j<6;j++)
            if((p->bar[j].type==PCI_BAR_MEM32 || p->bar[j].type==PCI_BAR_MEM64) &&
               p->bar[j].addr>=1ULL<<24 && p->bar[j].addr<end) end=p->bar[j].addr;
        if(p->header_type!=1) continue;
        for(int reg=0x20;reg<=0x24;reg+=4) { /* memory, prefetchable memory */
            uint32_t v=pci_config_read32(p->segment,p->bus,p->dev,p->func,reg);
            if(reg==0x24 && (v&15)==1 && pci_config_read32(p->segment,p->bus,p->dev,p->func,0x28))
                continue; /* above 4 GiB */
            uint64_t base=(uint64_t)(v&0xfff0)<<16, last=(v&0xfff00000)|0xfffff;
            if(base && base<=last && base<end) end=base;
        }
    }
    end&=~((uint64_t)PAGE_SIZE-1);
    __atomic_store_n(&cached,end,__ATOMIC_RELAXED);
    return end;
}

/* Exactly these addresses, for the whole life of the hardware context. PMM
 * doesn't own them: never pin or free them through it. Pages that an earlier
 * range has mapped are left as they are. */
static int map_identity(iommu_domain_t *d,uint64_t base,uint64_t end,unsigned prot) {
    uint64_t flags=d->kind==IOMMU_AMD ?
        1ULL|AMD_FC|((prot&IOMMU_READ)?AMD_R:0)|((prot&IOMMU_WRITE)?AMD_W:0) : prot;
    mapping_t **pos=&d->maps;
    while(base<end) {
        while(*pos && (*pos)->iova+(*pos)->size<=base) pos=&(*pos)->next;
        if(*pos && (*pos)->iova<=base) {
            base=(*pos)->iova+(*pos)->size;
            continue;
        }
        uint64_t size=(*pos && (*pos)->iova<end ? (*pos)->iova : end)-base, done=0;
        if(size/PAGE_SIZE>RESERVED_PAGES_MAX-d->reserved_pages) return -EFBIG;
        mapping_t *m=kmalloc(sizeof(*m));
        if(!m) return -ENOMEM;
        for(;done<size;done+=PAGE_SIZE) {
            uint64_t *e=entry_at(d,base+done,1,1);
            if(!e || *e) break;
            *e=(base+done)|flags;
        }
        if(done!=size) {
            clear_pages(d,base,done,1);
            kfree(m);
            return -ENOMEM;
        }
        *m=(mapping_t){.iova=base,.size=size,.permanent=1,.next=*pos};
        *pos=m;
        d->reserved_pages+=size/PAGE_SIZE;
        base+=size;
    }
    return 0;
}

/* The memory ranges DMAR/IVRS name for this requester: firmware (a USB keyboard
 * emulated by SMM, a management controller) makes the device use them.
 * For a driver in user space the boot memory inventory must confirm each of
 * them. A driver of the kernel (trusted) gets them all, as the firmware wrote
 * them: without a domain its device would reach all of the memory. */
static int install_reserved(iommu_domain_t *d,const iommu_route_t *r,int trusted) {
    const iommu_unit_t *u=iommu_unit_get(r->unit);
    iommu_reserved_t ranges[IOMMU_RESERVED_MAX];
    int n=iommu_pci_reserved(u->segment,r->requester>>8,(r->requester>>3)&31,
                            r->requester&7,ranges,IOMMU_RESERVED_MAX);
    if(n<0) return n;
    if(!n) return 0;
    if(!iommu_reserved_requested() || n>(int)IOMMU_RESERVED_MAX) return -ENOSYS;
    for(int i=0;i<n;i++) {
        iommu_reserved_t *a=&ranges[i];
        if(a->kind!=d->kind || a->last<a->base || a->last>=IOVA_LIMIT) return -EINVAL;
        /* An exclusion range is one the unit would not translate at all: the
         * same as a mapping of it to itself, with every access allowed. */
        unsigned prot=a->flags&IOMMU_RESERVED_EXCLUSION ? IOMMU_READ|IOMMU_WRITE :
            ((a->flags&IOMMU_RESERVED_READ)?IOMMU_READ:0) |
            ((a->flags&IOMMU_RESERVED_WRITE)?IOMMU_WRITE:0);
        if(!(a->flags&(IOMMU_RESERVED_UNITY|IOMMU_RESERVED_EXCLUSION)) || !prot) {
            if(trusted) continue;
            return -EINVAL;
        }
        uint64_t size=a->last-a->base+1;
        if(!trusted) {
            if((a->flags&IOMMU_RESERVED_EXCLUSION) || !range_ok(a->base,size,IOVA_LIMIT) ||
               (a->base<MSI_WINDOW_END && a->last>=MSI_WINDOW) || a->evidence!=BOOT_DMA_RESERVED ||
               !boot_memory_covers(a->base,size,0,0,BOOT_MEMORY_ALLOCATOR|BOOT_MEMORY_LOADER_RESERVED))
                return -EPERM; /* only EFI Reserved, never ACPI NVS/runtime */
            /* Also exclude the known ACPI table extents even if firmware mislabeled them. */
            for(int j=0;j<acpi_table_count();j++) {
                acpi_table_t *t=acpi_table(j);
                if(t && t->length && t->phys<=a->last &&
                   (t->phys>=a->base || a->base-t->phys<t->length)) return -EPERM;
            }
        }
        uint64_t base=a->base&~((uint64_t)PAGE_SIZE-1), end=(a->last|(PAGE_SIZE-1))+1;
        int err=0;
        /* Interrupts have their own way through the unit */
        if(base<MSI_WINDOW_END && end>MSI_WINDOW) {
            if(base<MSI_WINDOW) err=map_identity(d,base,MSI_WINDOW,prot);
            base=MSI_WINDOW_END;
        }
        if(!err) err=map_identity(d,base,end,prot);
        if(err) return err;
    }
    return 0;
}

/* Map a scatter list into one contiguous IOVA interval, with a PMM reference
 * for every mapped page. All-or-nothing even if allocating a table fails.
 * The supplied frames must already be allocated and held by the caller. */
int iommu_domain_map_aligned(iommu_domain_t *d, const uint64_t *frames, size_t pages,
                     uint64_t mask, unsigned prot, uint64_t alignment, uint64_t *iova) {
    if(d && !iommu_domain_healthy(d)) return -EIO;
    if(!d || !frames || !iova || !pages || pages > IOVA_LIMIT / PAGE_SIZE ||
       alignment<PAGE_SIZE || alignment>IOVA_LIMIT || (alignment&(alignment-1)) ||
       !prot || (prot & ~(IOMMU_READ | IOMMU_WRITE)))
        return -EINVAL;
    uint64_t len = (uint64_t)pages * PAGE_SIZE;
    uint64_t limit = mask >= IOVA_LIMIT - 1 ? IOVA_LIMIT :
                     (mask + 1) & ~((uint64_t)PAGE_SIZE - 1);
    uint64_t start = IOVA_FIRST, low_end = iova_low_end();
    mapping_t **pos = &d->maps;
    for(;;) {
        start=(start+alignment-1)&~(alignment-1);
        if(start < 1ULL<<32 && (start >= low_end || len > low_end - start))
            start = ((1ULL<<32)+alignment-1)&~(alignment-1);
        if(!*pos) break;
        mapping_t *m = *pos;
        if(start <= m->iova && len <= m->iova - start)
            break;
        if(start < m->iova + m->size) start = m->iova + m->size;
        pos = &m->next;
    }
    if(!range_ok(start, len, limit))
        return -ENOSPC;
    mapping_t *m = kmalloc(sizeof(*m));
    if(!m)
        return -ENOMEM;
    uint64_t flags = d->kind == IOMMU_AMD ?
        1ULL | AMD_FC | ((prot & IOMMU_READ) ? AMD_R : 0) |
               ((prot & IOMMU_WRITE) ? AMD_W : 0) :
        ((prot & IOMMU_READ) ? 1ULL : 0) | ((prot & IOMMU_WRITE) ? 2ULL : 0);
    size_t done = 0;
    int err = -ENOMEM;
    while(done<pages) {
        uint64_t pa=frames[done], va=start+(uint64_t)done*PAGE_SIZE;
        if(!pa || (pa&~PA_MASK) || pa>=HHDM_SIZE) { err=-EINVAL; break; }
        unsigned level=1;
        uint64_t *e=NULL;
        /* Prefer the largest supported, contiguous, naturally aligned run.
         * An existing lower-level table is never replaced: fall back to
         * smaller leaves instead of freeing hardware-visible page tables. */
        for(unsigned candidate=3;candidate>1;candidate--) {
            if(!(d->large_levels&(1u<<candidate))) continue;
            uint64_t span=level_size(candidate);
            size_t n=span/PAGE_SIZE;
            if(n>pages-done || ((va|pa)&(span-1)) || span>HHDM_SIZE-pa) continue;
            size_t j=1;
            while(j<n && frames[done+j]==pa+(uint64_t)j*PAGE_SIZE) j++;
            if(j!=n) continue;
            uint64_t *slot=entry_at(d,va,candidate,1);
            if(slot && !*slot) { level=candidate; e=slot; break; }
        }
        if(!e) e=entry_at(d,va,1,1);
        if(!e) break;
        if(*e) { err=-EEXIST; break; }
        size_t n=level_size(level)/PAGE_SIZE, pinned=0;
        for(;pinned<n;pinned++)
            if(!pmm_ref((void *)frames[done+pinned])) break;
        if(pinned!=n) {
            while(pinned) pmm_free((void *)frames[done+--pinned]);
            break;
        }
        *e=pa|flags|(level>1 && d->kind==IOMMU_INTEL?VTD_LARGE:0);
        large_count(d,level,1);
        done+=n;
    }
    if(done != pages) {
        if(clear_pages(d, start, (uint64_t)done * PAGE_SIZE, 0)) {
            *m = (mapping_t){.iova = start, .size = (uint64_t)done * PAGE_SIZE, .next = *pos};
            *pos = m;
            return -EIO;
        }
        kfree(m);
        return err;
    }
    *m = (mapping_t){.iova = start, .size = len, .next = *pos};
    *pos = m;
    if(sync_domain(d))
        return -EIO;
    if(d->bound) {
        __atomic_add_fetch(&counters[d->route.unit].maps, 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&counters[d->route.unit].mapped_pages, pages, __ATOMIC_RELAXED);
    }
    *iova = start;
    return 0;
}

int iommu_domain_map(iommu_domain_t *d,const uint64_t *frames,size_t pages,
                     uint64_t mask,unsigned prot,uint64_t *iova) {
    /* Match the natural alignment of a physically contiguous prefix.
     * Keep the old API usable on narrow DMA apertures: retry only ENOSPC,
     * which cannot have published any mapping or pinned frames. */
    if(d && frames && pages) {
        for(unsigned level=3;level>1;level--) {
            uint64_t span=level_size(level);
            size_t n=span/PAGE_SIZE;
            if(!(d->large_levels&(1u<<level)) || pages<n ||
               (frames[0]&(span-1))) continue;
            size_t j=1;
            while(j<n && frames[j]==frames[0]+(uint64_t)j*PAGE_SIZE) j++;
            if(j!=n) continue;
            int err=iommu_domain_map_aligned(d,frames,pages,mask,prot,span,iova);
            if(err!=-ENOSPC) return err;
        }
    }
    return iommu_domain_map_aligned(d,frames,pages,mask,prot,PAGE_SIZE,iova);
}

/* Only exact allocation intervals may be released. A live domain must
 * complete invalidation before releasing PMM references or IOVA. */
int iommu_domain_unmap(iommu_domain_t *d, uint64_t iova, size_t pages) {
    if(!d || !pages || pages > IOVA_LIMIT / PAGE_SIZE)
        return -EINVAL;
    mapping_t **pos = &d->maps;
    while(*pos && (*pos)->iova < iova)
        pos = &(*pos)->next;
    mapping_t *m = *pos;
    if(!m || m->iova != iova || m->size != (uint64_t)pages * PAGE_SIZE)
        return -ENOENT;
    if(m->permanent) return -EPERM;
    if(clear_pages(d, m->iova, m->size, 0)) return -EIO;
    *pos = m->next;
    kfree(m);
    if(d->bound) {
        __atomic_add_fetch(&counters[d->route.unit].unmaps, 1, __ATOMIC_RELAXED);
        __atomic_sub_fetch(&counters[d->route.unit].mapped_pages, pages, __ATOMIC_RELAXED);
    }
    return 0;
}

/* Software inspection of the resulting hardware-format page tables. */
int iommu_domain_lookup(iommu_domain_t *d, uint64_t iova, uint64_t *phys,
                        unsigned *prot) {
    if(!d || !phys || iova >= IOVA_LIMIT)
        return -EINVAL;
    unsigned level;
    uint64_t *e = find_leaf(d,iova,&level);
    if(!e || !present(d, *e))
        return -ENOENT;
    *phys = (*e & PA_MASK) | (iova & (level_size(level) - 1));
    if(prot)
        *prot = d->kind == IOMMU_AMD ?
            ((*e & AMD_R) ? IOMMU_READ : 0) | ((*e & AMD_W) ? IOMMU_WRITE : 0) :
            (unsigned)(*e & 3);
    return 0;
}

/* Called by the polling worker. Keep the snapshot small and avoid taking a
 * sleeping lock from AMD's IRQ-safe event-log reader. */
int iommu_fault_record(unsigned unit, uint16_t rid, unsigned reason, uint64_t address, int fatal) {
    if(unit >= IOMMU_MAX_UNITS) return 0;
    iommu_stats_t *s = &counters[unit];
    __atomic_fetch_or(&(fatal?requester_broken:requester_faults)[unit][rid>>6],1ULL<<(rid&63),__ATOMIC_RELEASE);
    __atomic_store_n(&s->last_requester, rid, __ATOMIC_RELAXED);
    __atomic_store_n(&s->last_reason, reason, __ATOMIC_RELAXED);
    __atomic_store_n(&s->last_address, address, __ATOMIC_RELAXED);
    uint64_t n = __atomic_add_fetch(&s->faults, 1, __ATOMIC_RELEASE);
    return fatal || n <= 64 || !(n & (n - 1));
}
void iommu_fault_overflow(unsigned unit) {
    /* Lost reports, not lost translations */
    if(unit < IOMMU_MAX_UNITS)
        __atomic_add_fetch(&counters[unit].overflows, 1, __ATOMIC_RELAXED);
}
int iommu_stats(unsigned unit, iommu_stats_t *out) {
    if(!out || !iommu_unit_get(unit)) return -EINVAL;
    iommu_stats_t *s = &counters[unit];
    *out = (iommu_stats_t){0};
    mutex_lock(&remap_lock);
    for(iommu_domain_t *o=owners[unit];o;o=o->owner_next) {
        out->domains++;
        out->reserved_pages+=o->reserved_pages;
        out->large_2m+=__atomic_load_n(&o->large_2m,__ATOMIC_RELAXED);
        out->large_1g+=__atomic_load_n(&o->large_1g,__ATOMIC_RELAXED);
    }
    out->failed = __atomic_load_n(&remapper_failed[unit], __ATOMIC_ACQUIRE);
    mutex_unlock(&remap_lock);
    out->maps = __atomic_load_n(&s->maps, __ATOMIC_RELAXED);
    out->unmaps = __atomic_load_n(&s->unmaps, __ATOMIC_RELAXED);
    out->mapped_pages = __atomic_load_n(&s->mapped_pages, __ATOMIC_RELAXED);
    out->invalidations = __atomic_load_n(&s->invalidations, __ATOMIC_RELAXED);
    out->failures = __atomic_load_n(&s->failures, __ATOMIC_RELAXED);
    out->faults = __atomic_load_n(&s->faults, __ATOMIC_ACQUIRE);
    out->overflows = __atomic_load_n(&s->overflows, __ATOMIC_RELAXED);
    out->last_requester = __atomic_load_n(&s->last_requester, __ATOMIC_RELAXED);
    out->last_reason = __atomic_load_n(&s->last_reason, __ATOMIC_RELAXED);
    out->last_address = __atomic_load_n(&s->last_address, __ATOMIC_RELAXED);
    return 0;
}
