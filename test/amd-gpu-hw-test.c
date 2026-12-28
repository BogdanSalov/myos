/* Mock MMIO tests for the hardware TLB handshake; no real GPU access. */
#include "../kernel/drivers/video/amd/amd_internal.h"

uint64_t amd_now_ns(void) { return 0; } /* deterministic iteration cap */
#define CHECK(x) do { if(!(x)) return __LINE__; } while(0)
static const amd_hub_regs_t *hub;
static unsigned writes, releases, requests, ack_reads, sem_reads;
static uint32_t last_request;
static int active, bad_range, no_ack, no_sem, bad_ack;

static void reset(const amd_hub_regs_t *h) {
    hub = h;
    writes = releases = requests = ack_reads = sem_reads = last_request = 0;
    active = bad_range = no_ack = no_sem = bad_ack = 0;
}
int amd_soc15_read(const amd_gpu_t *gpu, uint32_t base, uint32_t reg, uint32_t *out) {
    (void) gpu;
    if(base != hub->base || !out)
        return -1;
    if(reg == hub->range17) *out = bad_range ? 0 : 0xffffffffU;
    else if(reg == hub->range17 + 1) *out = 0x1fU;
    else if(reg == hub->context0 + AMD_TEST_VMID) *out = active ? 1U : 0U;
    else if(reg == hub->sem17) { sem_reads++; *out = no_sem ? 0U : 1U; }
    else if(reg == hub->req17) *out = last_request;
    else if(reg == hub->ack17) {
        ack_reads++;
        *out = bad_ack ? 0xffffffffU :
               requests && !no_ack ? (1U << AMD_TEST_VMID) : 0;
    } else return -1;
    return 0;
}
int amd_soc15_write(const amd_gpu_t *gpu, uint32_t base, uint32_t reg, uint32_t value) {
    (void) gpu;
    if(base != hub->base)
        return -1;
    if(reg == hub->req17) {
        requests++;
        last_request = value;
    } else if(reg == hub->sem17 && !value) releases++;
    else return -1;
    writes++;
    return 0;
}

int main(void) {
    amd_gpu_t gpu = {0};
    uint32_t req;
    CHECK(amd_tlb_request(15, &req) == 0 && req == 0x007c8000U);
    CHECK(amd_tlb_request(16, &req) < 0 && amd_tlb_request(15, NULL) < 0);

    reset(&amd_gfxhub_v1);
    CHECK(amd_tlb_invalidate_test(&gpu, hub) == AMD_HW_READY);
    CHECK(writes == 1 && requests == 1 && last_request == 0x007c8000U);
    CHECK(!sem_reads && !releases && ack_reads >= 2);

    reset(&amd_mmhub_v1);
    CHECK(amd_tlb_invalidate_test(&gpu, hub) == AMD_HW_READY);
    CHECK(writes == 2 && requests == 1 && releases == 1 && sem_reads == 1);

    reset(&amd_mmhub_v1);
    no_ack = 1;
    CHECK(amd_tlb_invalidate_test(&gpu, hub) == AMD_HW_TIMEOUT);
    CHECK(requests == 1 && releases == 1 && ack_reads <= 10002);

    reset(&amd_mmhub_v1);
    no_sem = 1;
    CHECK(amd_tlb_invalidate_test(&gpu, hub) == AMD_HW_TIMEOUT);
    CHECK(!writes && sem_reads == 10000);

    reset(&amd_gfxhub_v1);
    active = 1;
    CHECK(amd_tlb_invalidate_test(&gpu, hub) == AMD_HW_BUSY && !writes);
    reset(&amd_gfxhub_v1);
    bad_range = 1;
    CHECK(amd_tlb_invalidate_test(&gpu, hub) == AMD_HW_UNAVAILABLE && !writes);
    reset(&amd_gfxhub_v1);
    bad_ack = 1;
    CHECK(amd_tlb_invalidate_test(&gpu, hub) == AMD_HW_UNAVAILABLE && !writes);
    reset(&amd_gfxhub_v1);
    gpu.hw_unsafe = 1;
    CHECK(amd_tlb_invalidate_test(&gpu, hub) == AMD_HW_UNAVAILABLE && !writes);
    return 0;
}
