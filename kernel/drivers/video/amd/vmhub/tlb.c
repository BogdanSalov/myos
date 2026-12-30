#include "amd_internal.h"
#include <drivers/dma_mem.h>
#include "core/timeout.h"

/* Monotonic timeout plus an iteration cap; no scheduler sleep at boot. */
#define AMD_TLB_NS 10000000ULL
#define AMD_TLB_POLLS 10000U

int amd_tlb_request(unsigned vmid, uint32_t *out) {
    if(!out || vmid >= 16)
        return -1;
    *out = (1U << vmid) | AMD_TLB_INVALIDATE_ALL;
    return 0;
}
static int read32(amd_gpu_t *g, const amd_hub_regs_t *h, uint32_t reg, uint32_t *v) {
    return amd_soc15_read(g, h->base, reg, v);
}
static int write32(amd_gpu_t *g, const amd_hub_regs_t *h, uint32_t reg, uint32_t v) {
    return amd_soc15_write(g, h->base, reg, v);
}

/* Engine 17 is the host invalidation engine on GFX9. MMHUB requires its
 * semaphore to keep the block awake. No other driver is using this engine
 * during the single-threaded boot diagnostic. Never touch its range registers. */
static enum amd_hw_status invalidate(amd_gpu_t *g, const amd_hub_regs_t *h,
                                      unsigned vmid, int owned) {
    uint32_t lo, hi, v, req;
    if(g->hw_unsafe)
        return AMD_HW_UNAVAILABLE;
    if(amd_tlb_request(vmid, &req) < 0 ||
       read32(g, h, h->range17, &lo) < 0 ||
       read32(g, h, h->range17 + 1, &hi) < 0 ||
       lo != 0xffffffffU || hi != 0x1fU)
        return AMD_HW_UNAVAILABLE;
    if(read32(g, h, h->context0 + vmid, &v) < 0 || v == 0xffffffffU)
        return AMD_HW_UNAVAILABLE;
    if(!owned && (v & AMD_VM_CONTEXT_ENABLE))
        return AMD_HW_BUSY;
    /* Check ACK access before issuing an invalidation. */
    if(read32(g, h, h->ack17, &v) < 0 || v == 0xffffffffU)
        return AMD_HW_UNAVAILABLE;
    int held = 0;
    enum amd_hw_status result = AMD_HW_TIMEOUT;
    if(h->semaphore) {
        amd_timeout_t deadline = amd_timeout_start(AMD_TLB_NS, AMD_TLB_POLLS);
        while(amd_timeout_next(&deadline)) {
            if(read32(g, h, h->sem17, &v) < 0 || v == 0xffffffffU)
                return AMD_HW_UNAVAILABLE;
            if(v & 1U) { held = 1; break; }
            asm volatile("pause");
        }
        if(!held)
            return AMD_HW_TIMEOUT;
    }
    dma_wmb();
    if(write32(g, h, h->req17, req) < 0 ||
       read32(g, h, h->req17, &v) < 0 || v == 0xffffffffU) {
        result = AMD_HW_UNAVAILABLE;
        goto out;
    }
    /* The posted request read avoids a stale ACK on GFXHUB. */
    amd_timeout_t deadline = amd_timeout_start(AMD_TLB_NS, AMD_TLB_POLLS);
    while(amd_timeout_next(&deadline)) {
        if(read32(g, h, h->ack17, &v) < 0 || v == 0xffffffffU) {
            result = AMD_HW_UNAVAILABLE;
            break;
        }
        if(v & (1U << vmid)) {
            result = AMD_HW_READY;
            break;
        }
        asm volatile("pause");
    }
out:
    if(held && (write32(g, h, h->sem17, 0) < 0 ||
                read32(g, h, h->ack17, &v) < 0 || v == 0xffffffffU))
        result = AMD_HW_RESTORE_FAILED;
    return result;
}

enum amd_hw_status amd_tlb_invalidate_test(amd_gpu_t *g, const amd_hub_regs_t *h) {
    return invalidate(g,h,AMD_TEST_VMID,0);
}
enum amd_hw_status amd_tlb_invalidate_owned(amd_gpu_t *g, const amd_hub_regs_t *h) {
    if(!g || !g->gart.frozen) return AMD_HW_UNAVAILABLE;
    return invalidate(g,h,0,1);
}

/* One boot-owned private context; unlike VMID0, it owns four-level tables.
 * No unrestricted invalidate operation is exposed to a client. */
enum amd_hw_status amd_tlb_invalidate_client(amd_gpu_t *g,const amd_hub_regs_t *h) {
    if(!g || !g->client_vm.ctx || !g->client_vm.ctx->vm.frozen ||
       g->client_vm.vmid!=AMD_CLIENT_VMID)return AMD_HW_UNAVAILABLE;
    return invalidate(g,h,AMD_CLIENT_VMID,1);
}
