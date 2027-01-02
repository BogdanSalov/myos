/* Intel VT-d legacy translation, queued invalidation and optional xAPIC
 * interrupt remapping. Published tables remain owned by the kernel. */
#include <drivers/iommu.h>
#include <drivers/dma_mem.h>
#include <arch/x86_64/clock.h>
#include <mm/mm.h>
#include <mm/paging.h>
#include <shared/string.h>
#include <kmsg.h>
#include <shared/errno.h>
#include <proc/spinlock.h>

#define VTD_CAP       0x08
#define VTD_ECAP      0x10
#define VTD_GCMD      0x18
#define VTD_GSTS      0x1c
#define VTD_RTADDR    0x20
#define VTD_CCMD      0x28
#define VTD_PMEN      0x64
#define VTD_FSTS      0x34
#define VTD_FECTL     0x38
#define VTD_IQH       0x80
#define VTD_IQT       0x88
#define VTD_IQA       0x90
#define VTD_QIE       (1u << 26)
#define VTD_QI_ERRORS ((1u << 4) | (1u << 5) | (1u << 6))
#define QI_BYTES      PAGE_SIZE
#define VTD_TE        (1u << 31)
#define VTD_SRTP      (1u << 30)
#define VTD_WBF       (1u << 27)
#define VTD_BUSY      (1ULL << 63)
/* Persistent firmware settings that must never be silently cleared. */
#define VTD_OWNED     (VTD_TE | (1u << 29) | (1u << 28) | (1u << 26) | (1u << 25))
#define VTD_CFI       (1u << 23)
#define VTD_SIRTP     (1u << 24)
#define VTD_IRE       (1u << 25)
#define VTD_IRTA      0xb8
#define IR_ENTRIES    256

static uint32_t rd32(volatile uint8_t *r, unsigned off) {
    return *(volatile uint32_t *)(r + off);
}
static uint64_t rd64(volatile uint8_t *r, unsigned off) {
    return *(volatile uint64_t *)(r + off);
}
static void wr32(volatile uint8_t *r, unsigned off, uint32_t value) {
    *(volatile uint32_t *)(r + off) = value;
}
static void wr64(volatile uint8_t *r, unsigned off, uint64_t value) {
    *(volatile uint64_t *)(r + off) = value;
}

/* Bounded even if the clock has not been calibrated. */
static int wait32(volatile uint8_t *r, unsigned off, uint32_t mask, uint32_t value) {
    uint64_t start = clock_ns();
    for(unsigned i = 0; i < 1000000; i++) {
        if((rd32(r, off) & mask) == value)
            return 0;
        if(clock_ns() - start >= 100 * NSEC_PER_MSEC)
            break;
        asm volatile("pause");
    }
    return -1;
}
static int wait64(volatile uint8_t *r, unsigned off) {
    uint64_t start = clock_ns();
    for(unsigned i = 0; i < 1000000; i++) {
        if(!(rd64(r, off) & VTD_BUSY))
            return 0;
        if(clock_ns() - start >= 100 * NSEC_PER_MSEC)
            break;
        asm volatile("pause");
    }
    return -1;
}

typedef struct {
    volatile uint8_t *regs;
    uint64_t *contexts; /* 256 independent pages in translate mode */
    uint64_t cap;
    unsigned aw, iotlb;
    uint32_t cmd;
    int active, translated;
    unsigned fault_cursor;
    uint64_t *qi;
    volatile uint32_t *completion;
    dma_addr_t qi_pa, completion_pa;
    unsigned qi_tail, qi_sequence;
    int qi_active, qi_failed;
    volatile uint64_t *ir;
    dma_addr_t ir_pa;
    unsigned ir_next, ir_live;
    uint8_t ir_used[IR_ENTRIES]; /* 0 unused, 1 live, 2 retired */
    int ir_active, ir_failed;
} vtd_unit_t;
static vtd_unit_t vtd[IOMMU_MAX_UNITS];
/* PCI IRQ affinity runs with IRQs disabled. Never acquire a mutex here;
 * serialize DMA QI and IEC submissions with the same IRQ-safe lock. */
static spinlock_t qi_lock=SPINLOCK_INIT("VT-d QI");

/* 128-bit legacy queue, single serialized producer. Do not use MMIO
 * invalidation registers after QIE is enabled. The wait descriptor provides
 * completion of all preceding descriptors, not merely queue consumption. */
static int qi_push(vtd_unit_t *v, uint64_t lo, uint64_t hi) {
    unsigned next = (v->qi_tail + 16) % QI_BYTES;
    uint64_t head = rd64(v->regs, VTD_IQH);
    if(head >= QI_BYTES || (head & 15) || next == head)
        return -EIO;
    v->qi[v->qi_tail / 8] = lo;
    v->qi[v->qi_tail / 8 + 1] = hi;
    v->qi_tail = next;
    return 0;
}

static int qi_wait(vtd_unit_t *v) {
    if(v->qi_failed) return -EIO;
    uint32_t seq = ++v->qi_sequence;
    if(!seq) seq = ++v->qi_sequence;
    *v->completion = 0;
    if(qi_push(v, ((uint64_t)seq << 32) | (1ULL << 5) | (1ULL << 6) | 5,
               v->completion_pa))
        goto failed;
    dma_wmb();
    wr64(v->regs, VTD_IQT, v->qi_tail);
    uint64_t start = clock_ns();
    for(unsigned i=0; i<1000000; i++) {
        if(rd32(v->regs, VTD_FSTS) & VTD_QI_ERRORS) break;
        if(*v->completion == seq) {
            dma_rmb();
            if(!(rd32(v->regs, VTD_FSTS) & VTD_QI_ERRORS))
                return 0;
            break;
        }
        if(clock_ns()-start >= 100*NSEC_PER_MSEC) break;
        asm volatile("pause");
    }
failed:
    v->qi_failed = 1;
    printk(KERN_ERR "iommu: VT-d queued invalidation failed, FSTS=0x%x\n",
           rd32(v->regs,VTD_FSTS));
    return -EIO;
}

static int qi_flush(vtd_unit_t *v, unsigned did, int global) {
    if(v->qi_failed) return -EIO;
    if(global && qi_push(v, 1 | (1ULL << 4), 0)) goto failed;
    uint64_t desc = 2 | ((global ? 1ULL : 2ULL) << 4);
    if(!global) desc |= (uint64_t)did << 16;
    if(v->cap & (1ULL << 55)) desc |= 1ULL << 7;
    if(v->cap & (1ULL << 54)) desc |= 1ULL << 6;
    if(qi_push(v, desc, 0)) goto failed;
    return qi_wait(v);
failed:
    v->qi_failed = 1;
    return -EIO;
}

static int qi_start(vtd_unit_t *v) {
    /* QI and completion memory must be coherent and physically reachable. */
    v->qi = dma_alloc_coherent(QI_BYTES, 0xffffffffULL, &v->qi_pa);
    v->completion = dma_alloc_coherent(PAGE_SIZE, 0xffffffffULL, &v->completion_pa);
    if(!v->qi || !v->completion) {
        dma_free_coherent(v->qi,QI_BYTES);
        dma_free_coherent((void *)v->completion,PAGE_SIZE);
        v->qi = NULL;
        v->completion = NULL;
        return -ENOMEM; /* safe to stay on register invalidation */
    }
    if(rd32(v->regs,VTD_FSTS) & VTD_QI_ERRORS) {
        dma_free_coherent(v->qi,QI_BYTES);
        dma_free_coherent((void *)v->completion,PAGE_SIZE);
        v->qi = NULL;
        v->completion = NULL;
        return -EIO; /* stale firmware error: no queue publication */
    }
    wr64(v->regs,VTD_IQT,0);
    dma_wmb();
    wr64(v->regs,VTD_IQA,v->qi_pa); /* QS=0: 4 KiB, DW=0: 128-bit */
    v->cmd |= VTD_QIE;
    wr32(v->regs,VTD_GCMD,v->cmd);
    if(wait32(v->regs,VTD_GSTS,VTD_QIE,VTD_QIE) ||
       rd64(v->regs,VTD_IQH) != 0) {
        v->qi_failed = 1;
        return -EIO; /* published memory must stay pinned */
    }
    v->qi_active = 1;
    return qi_flush(v,0,1);
}

int iommu_vtd_qi_status(unsigned index) {
    if(index >= IOMMU_MAX_UNITS) return 0;
    return vtd[index].qi_failed ? -1 : vtd[index].qi_active;
}
static int flush(vtd_unit_t *v, unsigned did, int global) {
    if(v->qi_failed) return -EIO;
    if(v->qi_active) {
        uint64_t f=spin_lock_irqsave(&qi_lock);
        int err=qi_flush(v,did,global);
        spin_unlock_irqrestore(&qi_lock,f);
        return err;
    }
    volatile uint8_t *r = v->regs;
    asm volatile("mfence" ::: "memory");
    if(v->cap & (1ULL << 4)) {
        wr32(r, VTD_GCMD, v->cmd | VTD_WBF);
        if(wait32(r, VTD_GSTS, VTD_WBF, 0))
            return -EIO;
    }
    if(wait64(r, VTD_CCMD) || wait64(r, v->iotlb + 8))
        return -EIO;
    if(global) {
        wr64(r, VTD_CCMD, VTD_BUSY | (1ULL << 61));
        if(wait64(r, VTD_CCMD) || ((rd64(r, VTD_CCMD) >> 59) & 3) != 1)
            return -EIO;
    }
    uint64_t inv = VTD_BUSY | ((global ? 1ULL : 2ULL) << 60);
    if(!global) inv |= (uint64_t)did << 32;
    if(v->cap & (1ULL << 55)) inv |= 1ULL << 49;
    if(v->cap & (1ULL << 54)) inv |= 1ULL << 48;
    wr64(r, v->iotlb + 8, inv);
    if(wait64(r, v->iotlb + 8)) return -EIO;
    unsigned actual = (rd64(r, v->iotlb + 8) >> 57) & 3;
    /* Hardware may flush more broadly than requested, but not less. */
    if(actual != 1 && (global || actual != 2)) return -EIO;
    return 0;
}

/* Caller holds the remapper lock and has quiesced the requester before
 * changing its context. A failed flush leaves the context and root pinned. */
int iommu_vtd_context(unsigned index, uint16_t rid, uint64_t root, unsigned did, int change) {
    vtd_unit_t *v = &vtd[index];
    if(!v->active || !v->translated || v->qi_failed)
        return -ENOSYS;
    if(change) {
        volatile uint64_t *e = v->contexts + (unsigned)rid * 2;
        e[0] = 0;
        asm volatile("mfence" ::: "memory");
        if(flush(v, 0, 1))
            return -EIO;
        e[1] = root ? ((uint64_t)did << 8) | 2 : (1ULL << 8) | v->aw;
        asm volatile("sfence" ::: "memory");
        e[0] = root ? root | 1 : (2ULL << 2) | 1;
    }
    return flush(v, did, change);
}

void iommu_vtd_probe(iommu_unit_t *u, unsigned index, int enable, int translated) {
    volatile uint8_t *r = vmm_map_mmio(u->base, PAGE_SIZE, 0);
    if(!r || rd32(r, 0) == 0xffffffffu || !(rd32(r, 0) & 0xf0)) {
        u->state = IOMMU_FAILED;
        return;
    }
    u->cap = rd64(r, VTD_CAP);
    u->ecap = rd64(r, VTD_ECAP);
    uint32_t status = rd32(r, VTD_GSTS);
    if((status & VTD_OWNED) ||
       ((u->cap & (3ULL << 5)) && (rd32(r, VTD_PMEN) & ((1u << 31) | 1)))) {
        u->state = IOMMU_FIRMWARE_ACTIVE;
        return;
    }
    if(!enable)
        return;

    unsigned sagaw = (u->cap >> 8) & 31, aw = 0;
    unsigned iotlb = ((u->ecap >> 8) & 0x3ff) * 16;
    /* Require coherent table walks, legacy pass-through and register IOTLB
     * inside the mapped page for bootstrap. Scalable mode is not supported. */
    if((translated && (!(sagaw & 4) || ((u->cap >> 16) & 63) < 47 ||
                       (u->cap & (3ULL << 54)) != (3ULL << 54))) ||
       !sagaw || !(u->ecap & 1) || !(u->ecap & (1ULL << 6)) ||
       iotlb < 0x80 || iotlb > PAGE_SIZE - 16) {
        u->state = IOMMU_UNSUPPORTED;
        return;
    }
    for(unsigned i = 0; i < 5; i++)
        if(sagaw & (1u << i))
            aw = i;
    if(wait64(r, VTD_CCMD) || wait64(r, iotlb + 8)) {
        u->state = IOMMU_FAILED;
        return;
    }
    /* Below 4 GiB also satisfies the physical address width of legacy units. */
    void *root_phys = pmm_malloc_contiguous_below(1, 0xffffffffULL);
    unsigned nctx = translated ? 256 : 1;
    void *ctx_phys = pmm_malloc_contiguous_below(nctx, 0xffffffffULL);
    if(!root_phys || !ctx_phys) {
        if(root_phys) pmm_free(root_phys);
        if(ctx_phys) pmm_free_range(ctx_phys, nctx);
        u->state = IOMMU_FAILED;
        return;
    }
    uint64_t *root = PHYS_TO_VIRT(root_phys), *ctx = PHYS_TO_VIRT(ctx_phys);
    memset(root, 0, PAGE_SIZE);
    memset(ctx, 0, (size_t)nctx * PAGE_SIZE);
    for(unsigned i = 0; i < nctx * 256; i++) {
        ctx[i * 2 + 1] = (1ULL << 8) | aw;
        ctx[i * 2] = (2ULL << 2) | 1;
    }
    for(unsigned i = 0; i < 256; i++)
        root[i * 2] = ((uint64_t)ctx_phys + (translated ? i * PAGE_SIZE : 0)) | 1;
    asm volatile("mfence" ::: "memory");

    /* Preserve compatibility interrupt setting. All other persistent
     * facilities were checked inactive; never take over active firmware. */
    uint32_t cmd = status & VTD_CFI;
    if(u->cap & (1ULL << 4)) {
        wr32(r, VTD_GCMD, cmd | VTD_WBF);
        if(wait32(r, VTD_GSTS, VTD_WBF, 0)) {
            pmm_free(root_phys);
            pmm_free_range(ctx_phys, nctx);
            u->state = IOMMU_FAILED;
            return;
        }
    }
    wr64(r, VTD_RTADDR, (uint64_t)root_phys);
    wr32(r, VTD_GCMD, cmd | VTD_SRTP);
    if(wait32(r, VTD_GSTS, VTD_SRTP, VTD_SRTP))
        goto failed;
    wr64(r, VTD_CCMD, VTD_BUSY | (1ULL << 61));
    if(wait64(r, VTD_CCMD) || ((rd64(r, VTD_CCMD) >> 59) & 3) != 1)
        goto failed;
    uint64_t inv = VTD_BUSY | (1ULL << 60);
    if(u->cap & (1ULL << 55)) inv |= 1ULL << 49;
    if(u->cap & (1ULL << 54)) inv |= 1ULL << 48;
    wr64(r, iotlb + 8, inv);
    if(wait64(r, iotlb + 8) || ((rd64(r, iotlb + 8) >> 57) & 3) != 1)
        goto failed;
    wr32(r, VTD_FECTL, rd32(r, VTD_FECTL) | (1u << 31)); /* use polling, no unconfigured MSI */
    wr32(r, VTD_GCMD, cmd | VTD_TE);
    if(wait32(r, VTD_GSTS, VTD_TE, VTD_TE))
        goto failed;
    vtd[index] = (vtd_unit_t){.regs = r, .contexts = ctx, .cap = u->cap,
        .aw = aw, .iotlb = iotlb, .cmd = cmd | VTD_TE,
        .active = 1, .translated = translated};
    if(translated && (u->ecap & (1ULL << 1))) {
        int err = qi_start(&vtd[index]);
        if(err && vtd[index].qi_failed) {
            /* Keep pass-through contexts intact, reject translated attachment.
             * Do not switch back to register commands on uncertain QIE. */
            vtd[index].translated = 0;
            u->state = IOMMU_FAILED;
            printk(KERN_ERR "iommu: VT-d queue setup failed; pass-through retained\n");
            return;
        }
        if(!err) printk(KERN_INFO "iommu: VT-d queued invalidation enabled unit=%u\n",index);
        else printk(KERN_WARNING "iommu: VT-d using register invalidation unit=%u\n",index);
    }
    u->state = IOMMU_PASSTHROUGH;
    return;

failed:
    /* The hardware may still reference the new tables. Keep them pinned;
     * request translation off and report failure, not successful fallback. */
    wr32(r, VTD_GCMD, cmd);
    if(wait32(r, VTD_GSTS, VTD_TE, 0))
        printk(KERN_ERR "iommu: VT-d at 0x%lx did not acknowledge disable\n", u->base);
    u->state = IOMMU_FAILED;
}

/* Global or single-index interrupt-entry cache invalidation. Caller owns
 * qi_lock (boot initialization is single-threaded). */
static int iec(vtd_unit_t *v,int index) {
    uint64_t desc=4;
    if(index>=0) desc|=(1ULL<<4)|((uint64_t)(unsigned)index<<32);
    if(v->qi_failed || qi_push(v,desc,0)) {
        v->qi_failed=1;
        return -EIO;
    }
    return qi_wait(v);
}

/* xAPIC compatibility is deliberately retained until all interrupt sources
 * have been converted. This is not interrupt isolation for hostile devices. */
int iommu_vtd_ir_start(unsigned unit) {
    const iommu_unit_t *u=iommu_unit_get(unit);
    if(!u || u->kind!=IOMMU_INTEL || !(u->ecap&(1ULL<<3))) return -ENOSYS;
    vtd_unit_t *v=&vtd[unit];
    if(!v->active || !v->translated || !v->qi_active || v->qi_failed || v->ir)
        return -ENOSYS;
    v->ir=dma_alloc_coherent(PAGE_SIZE,0xffffffffULL,&v->ir_pa);
    if(!v->ir) return -ENOMEM;
    dma_wmb();
    wr64(v->regs,VTD_IRTA,v->ir_pa|7); /* 2^(7+1) entries, EIME=0 */
    /* The specification wants one command per write, each acknowledged
     * before the next. Compatibility format goes on before remapping:
     * IOAPIC and HPET still use it. */
    wr32(v->regs,VTD_GCMD,v->cmd|VTD_SIRTP);
    if(wait32(v->regs,VTD_GSTS,VTD_SIRTP,VTD_SIRTP)) goto fail;
    if(iec(v,-1)) goto fail;
    wr32(v->regs,VTD_GCMD,v->cmd|VTD_CFI);
    if(wait32(v->regs,VTD_GSTS,VTD_CFI,VTD_CFI)) goto fail;
    v->cmd|=VTD_CFI|VTD_IRE;
    wr32(v->regs,VTD_GCMD,v->cmd);
    if(wait32(v->regs,VTD_GSTS,VTD_IRE,VTD_IRE)) goto fail;
    v->ir_active=1;
    return 0;
fail:
    v->cmd&=~VTD_IRE;
    wr32(v->regs,VTD_GCMD,v->cmd);
    if(wait32(v->regs,VTD_GSTS,VTD_IRE,0)) {
        v->ir_failed=1;
        printk(KERN_ERR "iommu: VT-d interrupt remapping disable unconfirmed unit=%u\n",unit);
        return -EIO;
    }
    /* Remapping is off for sure: devices keep ordinary MSIs. Only
     * the published table stays allocated. */
    return -ENOSYS;
}

int iommu_vtd_ir_status(unsigned unit) {
    if(unit>=IOMMU_MAX_UNITS) return 0;
    vtd_unit_t *v=&vtd[unit];
    return v->ir_failed || (v->ir_active && v->qi_failed) ? -1 : v->ir_active;
}

unsigned iommu_vtd_ir_count(unsigned unit) {
    if(unit>=IOMMU_MAX_UNITS) return 0;
    return __atomic_load_n(&vtd[unit].ir_live,__ATOMIC_RELAXED);
}

static uint64_t irte_low(uint8_t vector,uint8_t apic) {
    return 1ULL|((uint64_t)vector<<16)|((uint64_t)apic<<40);
}

int iommu_vtd_ir_alloc(unsigned unit,uint16_t requester,uint8_t vector,uint8_t apic,
                       unsigned *index,uint32_t *address,uint16_t *data) {
    if(unit>=IOMMU_MAX_UNITS || !index || !address || !data || vector<32 || apic==255)
        return -EINVAL;
    vtd_unit_t *v=&vtd[unit];
    uint64_t f=spin_lock_irqsave(&qi_lock);
    int err=-ENOSYS;
    if(!v->ir_active || v->ir_failed || v->qi_failed) goto out;
    err=-ENOSPC;
    if(v->ir_next>=IR_ENTRIES) goto out;
    unsigned n=v->ir_next++;
    /* SVT=01 (exact source ID), SQ=00 (all requester bits). */
    v->ir[n*2+1]=(uint64_t)requester|(1ULL<<18);
    dma_wmb();
    v->ir[n*2]=irte_low(vector,apic);
    if(iec(v,(int)n)) {
        v->ir_used[n]=2;
        v->ir_failed=1;
        err=-EIO;
        goto out;
    }
    v->ir_used[n]=1;
    __atomic_add_fetch(&v->ir_live,1,__ATOMIC_RELAXED);
    *index=n;
    *address=0xfee00010u|(n<<5); /* remappable, single vector, SHV=0 */
    *data=0;
    err=0;
out:
    spin_unlock_irqrestore(&qi_lock,f);
    return err;
}

int iommu_vtd_ir_retarget(unsigned unit,unsigned index,uint8_t vector,uint8_t apic) {
    if(unit>=IOMMU_MAX_UNITS || index>=IR_ENTRIES || vector<32 || apic==255) return -EINVAL;
    vtd_unit_t *v=&vtd[unit];
    uint64_t f=spin_lock_irqsave(&qi_lock);
    int err=-EIO;
    if(v->ir_active && !v->ir_failed && !v->qi_failed && v->ir_used[index]==1) {
        /* Aligned 64-bit store: source validation remains unchanged. */
        v->ir[index*2]=irte_low(vector,apic);
        err=iec(v,(int)index);
        if(err) v->ir_failed=1;
    }
    spin_unlock_irqrestore(&qi_lock,f);
    return err;
}

int iommu_vtd_ir_release(unsigned unit,unsigned index) {
    if(unit>=IOMMU_MAX_UNITS || index>=IR_ENTRIES) return -EINVAL;
    vtd_unit_t *v=&vtd[unit];
    uint64_t f=spin_lock_irqsave(&qi_lock);
    int err=-EIO;
    if(v->ir_active && !v->ir_failed && !v->qi_failed && v->ir_used[index]==1) {
        v->ir[index*2]=0;
        err=iec(v,(int)index);
        if(err) v->ir_failed=1;
        else {
            v->ir[index*2+1]=0;
            v->ir_used[index]=2; /* don't recycle: stale MSI may be in flight */
            __atomic_sub_fetch(&v->ir_live,1,__ATOMIC_RELAXED);
        }
    }
    spin_unlock_irqrestore(&qi_lock,f);
    return err;
}

static spinlock_t fault_lock=SPINLOCK_INIT("VT-d faults");

/* Called by the worker and by drivers that wait for their DMA.
 * Primary fault records are W1C. Poll only remappers owned by this kernel
 * and only records within the mapped MMIO page. Limit log work per tick. */
void iommu_vtd_poll(void) {
    uint64_t f = spin_lock_irqsave(&fault_lock);
    for(unsigned i = 0; i < IOMMU_MAX_UNITS; i++) {
        vtd_unit_t *v = &vtd[i];
        if(!v->active) continue;
        unsigned off = ((v->cap >> 24) & 0x3ff) * 16;
        unsigned count = ((v->cap >> 40) & 0xff) + 1;
        if(off < 0x80 || off >= PAGE_SIZE || count > (PAGE_SIZE - off) / 16)
            continue;
        uint32_t status = rd32(v->regs, VTD_FSTS);
        if(!(status & 3)) continue;
        for(unsigned n = 0; n < count && n < 32; n++) {
            unsigned pos = off + 16 * v->fault_cursor;
            v->fault_cursor = (v->fault_cursor + 1) % count;
            uint64_t hi = rd64(v->regs, pos + 8);
            if(!(hi >> 63)) continue;
            uint64_t lo = rd64(v->regs, pos);
            unsigned reason = (hi >> 32) & 255; /* FR: bits 103:96 of the record */
            /* 5, 6: a write or a read without permission; the others are about the tables */
            if(iommu_fault_record(i, (uint16_t)hi, reason, lo & ~0xfffULL, reason != 5 && reason != 6))
                printk(KERN_WARNING "iommu: VT-d fault unit=%u rid=%04x reason=%02x addr=0x%lx raw=0x%lx\n",
                       i, (unsigned)(hi & 0xffff), reason, lo & ~0xfffULL, hi);
            wr32(v->regs, pos + 12, 1u << 31);
        }
        if(status & 1) {
            iommu_fault_overflow(i);
            printk(KERN_WARNING "iommu: VT-d primary fault overflow unit=%u\n", i);
            wr32(v->regs, VTD_FSTS, 1);
        }
    }
    spin_unlock_irqrestore(&fault_lock, f);
}
