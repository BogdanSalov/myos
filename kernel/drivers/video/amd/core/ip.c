#include "amd_internal.h"
#include <proc/props.h>

/* Discovery is separate from future SW/HW init. No planned block is called
 * initialized. Required GMC discovery failing prevents the PCI claim. */
typedef struct {
    enum amd_ip id;
    int required;
    int (*discover)(amd_gpu_t *);
} amd_discovery_step_t;

/* NBIO snapshot is optional; a failed extended snapshot must not prevent
 * the existing conservative framebuffer probe. */
static int nbio(amd_gpu_t *gpu) { return amd_nbio_discover(gpu); }
static int bios(amd_gpu_t *gpu) {
    amd_bios_discover(gpu);
    return gpu->bios_state == AMD_BIOS_VALID ? 0 : -1;
}

static const amd_discovery_step_t steps[] = {
    { AMD_IP_NBIO, 0, nbio },
    { AMD_IP_GMC, 1, amd_memory_discover },
    { AMD_IP_BIOS, 0, bios },
};

int amd_ip_discover(amd_gpu_t *gpu) {
    for(unsigned i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
        const amd_discovery_step_t *s = &steps[i];
        int r = s->discover(gpu);
        gpu->ip[s->id] = r == 0 ? AMD_IP_DISCOVERED : AMD_IP_FAILED;
        if(r < 0 && s->required)
            return -1;
    }
    amd_vram_discover(gpu);
    amd_hdp_discover(gpu);
    amd_smu_discover(gpu);
    amd_gfx_inspect(gpu);
    if(gpu->asic->device==AMD_DEVICE_LUCIENNE)
        gpu->ip[AMD_IP_GFX]=gpu->gfx_hw.valid?AMD_IP_DISCOVERED:AMD_IP_FAILED;
    return 0;
}

void amd_ip_inspect(const amd_gpu_t *gpu, struct props *p) {
    static const char *const names[] = {
        "NBIO", "GMC", "BIOS", "PSP", "IH", "SDMA", "GFX", "DISPLAY", "SMU", "VCN"
    };
    for(unsigned i = 0; i < AMD_IP_COUNT; i++) {
        if(!gpu->asic->ip_versions[i] && gpu->ip[i] == AMD_IP_PLANNED)
            continue;
        prop_part(p, "%s", names[i]);
        if(gpu->asic->ip_versions[i])
            prop_text(p, "expected_ip", "%s", gpu->asic->ip_versions[i]);
        prop_text(p, "state", "%s", gpu->ip[i] == AMD_IP_DISCOVERED ? "discovered" :
                  gpu->ip[i] == AMD_IP_FAILED ? "unavailable" : "planned");
    }
    prop_part(p, "%s", "");
}
