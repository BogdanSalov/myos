#include "amd_internal.h"

void amd_hub_apertures(amd_gpu_t *gpu, const amd_hub_regs_t *h, amd_hub_state_t *s) {
    s->apertures_valid = 0;
    uint32_t *values[] = { &s->agp_top, &s->agp_bot, &s->sys_low, &s->sys_high, &s->l1, &s->l2 };
    uint32_t regs[] = { h->agp_top, h->agp_bot, h->sys_low, h->sys_high, h->l1, h->l2 };
    for(unsigned i = 0; i < sizeof(regs) / sizeof(regs[0]); i++)
        if(amd_soc15_read(gpu, h->base, regs[i], values[i]) < 0 ||
           *values[i] == 0xffffffffU)
            return;
    s->apertures_valid = 1;
}

static int overlaps(const amd_gart_plan_t *p, uint32_t low, uint32_t high, unsigned shift) {
    if(low > high) /* disabled range */
        return 0;
    uint64_t lo = (uint64_t) low << shift;
    uint64_t end = ((uint64_t) high + 1) << shift;
    return p->start < end && lo <= p->end;
}

int amd_gart_plan_avoids_apertures(const amd_gart_plan_t *p, const amd_hub_state_t *s) {
    if(!p || !p->valid || p->start > p->end || !s || !s->apertures_valid)
        return 0;
    return !overlaps(p, s->agp_bot & 0xffffffU, s->agp_top & 0xffffffU, 24) &&
           !overlaps(p, s->sys_low & 0x3fffffffU, s->sys_high & 0x3fffffffU, 18);
}
