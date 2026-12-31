#include "amd_internal.h"

/* Boot-only lifecycle. No concurrent runtime clients or interrupt handlers
 * are installed yet. Failed restoration is terminal for this boot. */
int amd_lifecycle_move(amd_gpu_t *g, enum amd_lifecycle next) {
    if(!g || g->hw_unsafe || g->lifecycle == AMD_LIFE_QUARANTINED)
        return -1;
    switch(g->lifecycle) {
    case AMD_LIFE_NEW:
        if(next != AMD_LIFE_DISCOVERED) return -1;
        break;
    case AMD_LIFE_DISCOVERED:
        if(next != AMD_LIFE_PREPARING) return -1;
        break;
    case AMD_LIFE_PREPARING:
        if(next != AMD_LIFE_PREPARED && next != AMD_LIFE_FAILED) return -1;
        break;
    case AMD_LIFE_PREPARED:
        if(next != AMD_LIFE_DISCOVERED) return -1;
        break;
    default:
        return -1;
    }
    g->lifecycle = next;
    return 0;
}
void amd_quarantine(amd_gpu_t *g) {
    g->hw_unsafe = 1;
    g->lifecycle = AMD_LIFE_QUARANTINED;
    if(g->gart.allocator.quarantine)g->gart.allocator.quarantine(g->gart.allocator.owner);
}
const char *amd_lifecycle_name(enum amd_lifecycle s) {
    switch(s) {
    case AMD_LIFE_NEW: return "new";
    case AMD_LIFE_DISCOVERED: return "discovered";
    case AMD_LIFE_PREPARING: return "preparing";
    case AMD_LIFE_PREPARED: return "prepared";
    case AMD_LIFE_FAILED: return "failed";
    case AMD_LIFE_QUARANTINED: return "quarantined";
    default: return "unknown";
    }
}
