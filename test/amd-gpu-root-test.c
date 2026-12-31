#include "../kernel/drivers/video/amd/amd_internal.h"
#define CHECK(x) do { if(!(x)) return __LINE__; } while(0)
static uint32_t r[6], saved[6], control;
static unsigned writes, fail_at;
static const amd_hub_regs_t *hub = &amd_gfxhub_v1;
static int index_of(uint32_t reg) {
    uint32_t n = AMD_TEST_VMID * 2U;
    uint32_t a[] = {hub->pt_base0+n, hub->pt_base0+n+1, hub->pt_start0+n,
                    hub->pt_start0+n+1, hub->pt_end0+n, hub->pt_end0+n+1};
    for(int i = 0; i < 6; i++) if(a[i] == reg) return i;
    return -1;
}
int amd_soc15_read(const amd_gpu_t *g, uint32_t base, uint32_t reg, uint32_t *v) {
    (void)g;
    if(base != hub->base) return -1;
    if(reg == hub->context0 + AMD_TEST_VMID) { *v = control; return 0; }
    int i = index_of(reg); if(i < 0) return -1;
    *v = r[i]; return 0;
}
int amd_soc15_write(const amd_gpu_t *g, uint32_t base, uint32_t reg, uint32_t v) {
    (void)g;
    if(base != hub->base) return -1;
    int i = index_of(reg); if(i < 0) return -1;
    r[i] = v; /* emulate a partial write even when reporting failure */
    return ++writes == fail_at ? -1 : 0;
}
int main(void) {
    amd_gpu_t gpu = {0};
    CHECK(amd_gart_plan(0x200000, AMD_GART_BYTES, 0, 0x20000000, &gpu.gart_plan) == 0);
    CHECK(gpu.gart_plan.root == 0x200007 && !(gpu.gart_plan.start & 0xffffffffULL));
    CHECK(gpu.gart_plan.end - gpu.gart_plan.start + 1 == AMD_GART_BYTES);
    CHECK(gpu.gart_plan.start == (1ULL<<32));
    CHECK(gpu.gart_plan.end < (1ULL<<40));
    amd_gart_plan_t low;
    CHECK(amd_gart_plan(0x200000, AMD_GART_BYTES, 1ULL<<32, 0x20000000, &low)==0);
    CHECK(low.start == (2ULL<<32) && low.end < (1ULL<<40));
    CHECK(amd_gart_plan(0x200000, AMD_GART_BYTES, 1ULL<<32, (1ULL<<40)-(1ULL<<32), &low)==0);
    CHECK(low.start==0 && low.end==AMD_GART_BYTES-1);
    amd_gart_plan_t bad;
    CHECK(amd_gart_plan(AMD_GFX9_DMA_MASK - 4095, AMD_GART_BYTES, 0, 4096, &bad) < 0);
    CHECK(amd_gart_plan(0x200001, AMD_GART_BYTES, 0, 4096, &bad) < 0);
    amd_hub_state_t state = {.apertures_valid = 1, .agp_bot = 1, .agp_top = 0,
        .sys_low = 1, .sys_high = 0};
    CHECK(amd_gart_plan_avoids_apertures(&gpu.gart_plan, &state));
    state.sys_low = (uint32_t)(gpu.gart_plan.start >> 18);
    state.sys_high = state.sys_low;
    CHECK(!amd_gart_plan_avoids_apertures(&gpu.gart_plan, &state));
    for(unsigned i = 0; i < 6; i++) saved[i] = r[i] = 100 + i;
    CHECK(amd_hub_root_test(&gpu, hub) == AMD_HW_READY && writes == 12);
    for(unsigned i = 0; i < 6; i++) CHECK(r[i] == saved[i]);
    writes = 0; fail_at = 3;
    CHECK(amd_hub_root_test(&gpu, hub) == AMD_HW_UNAVAILABLE && writes == 6);
    for(unsigned i = 0; i < 6; i++) CHECK(r[i] == saved[i]);
    writes = 0; fail_at = 7;
    CHECK(amd_hub_root_test(&gpu, hub) == AMD_HW_RESTORE_FAILED && writes == 12);
    writes = 0; fail_at = 0; r[1] = 0xffffffffU;
    CHECK(amd_hub_root_test(&gpu, hub) == AMD_HW_UNAVAILABLE && !writes);
    r[1] = saved[1];
    gpu.hw_unsafe = 1;
    CHECK(amd_hub_root_test(&gpu, hub) == AMD_HW_UNAVAILABLE && !writes);
    gpu.hw_unsafe = 0;
    control = 1; writes = 0;
    CHECK(amd_hub_root_test(&gpu, hub) == AMD_HW_BUSY && !writes);
    uint8_t cmd[AMD_PSP_CMD_BYTES], frame[AMD_PSP_FRAME_BYTES];
    uint64_t va = gpu.gart_plan.start + 4096;
    CHECK(amd_psp_encode_load(cmd, sizeof(cmd), va, 4096, 0) == 0);
    CHECK(amd_le32(cmd) == 1024 && amd_le32(cmd+4) == 1 && amd_le32(cmd+8) == 6);
    CHECK(amd_le32(cmd+28) == (uint32_t)va && amd_le32(cmd+32) == (uint32_t)(va>>32));
    CHECK(amd_le32(cmd+36) == 4096 && amd_le32(cmd+40) == 9 && !cmd[864]);
    CHECK(amd_psp_encode_load(cmd, sizeof(cmd), va+1, 4096, 0) < 0);
    CHECK(amd_psp_encode_frame(frame, sizeof(frame), va, va+4096, 1) == 0);
    CHECK(amd_le32(frame+8) == 1024 && amd_le32(frame+20) == 1 && !frame[63]);
    CHECK(amd_psp_encode_frame(frame, sizeof(frame), va, va+4097, 1) < 0);
    return 0;
}
