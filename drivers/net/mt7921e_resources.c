/*
 * MyOS-native MT7921E firmware resource allocator.
 *
 * This is a bounded resource manager, not a copy of a Linux wireless object
 * model. It owns the lifetime of the three firmware indices needed by the
 * current BSS/STA command builders. Hardware-specific usable ranges are
 * provided by a validated chip profile rather than guessed here.
 */
#include <types.h>
#include <lib/string.h>
#include <drivers/net/mt7921e_resources.h>
#include <proc/spinlock.h>

#ifdef MT7921E_RESOURCES_TEST
/* The user-space systest build is single-threaded and has no kernel lock ABI. */
static uint64_t resource_lock_acquire(void) { return 0U; }
static void resource_lock_release(uint64_t flags) { (void)flags; }
#else
static spinlock_t resource_lock = SPINLOCK_INIT("mt7921e resources");
static uint64_t resource_lock_acquire(void) {
    return spin_lock_irqsave(&resource_lock);
}
static void resource_lock_release(uint64_t flags) {
    spin_unlock_irqrestore(&resource_lock, flags);
}
#endif

typedef struct {
    uint32_t generation;
    uint8_t used;
} resource_slot_t;

static resource_slot_t bss_slots[MT7921E_RESOURCE_BSS_SPACE];
static resource_slot_t omac_slots[MT7921E_RESOURCE_OMAC_SPACE];
static resource_slot_t wlan_slots[MT7921E_RESOURCE_WLAN_SPACE];
static mt7921e_resource_limits_t resource_limits;
static uint32_t next_generation = 1U;
static int resources_initialized;
static int range_valid(uint16_t first, uint16_t count,
                       uint16_t space) {
    return count != 0U && first < space &&
           count <= (uint16_t)(space - first);
}

static int handle_matches_locked(const mt7921e_resource_handle_t *h) {
    if(!resources_initialized || h == NULL || h->generation == 0U)
        return 0;
    if(h->bss_index < resource_limits.bss_first ||
       h->omac_index < resource_limits.omac_first ||
       h->wlan_index < resource_limits.wlan_first)
        return 0;
    if((uint16_t)h->bss_index >=
           resource_limits.bss_first + resource_limits.bss_count ||
       (uint16_t)h->omac_index >=
           resource_limits.omac_first + resource_limits.omac_count ||
       h->wlan_index >=
           resource_limits.wlan_first + resource_limits.wlan_count)
        return 0;

    const resource_slot_t *b = &bss_slots[h->bss_index];
    const resource_slot_t *o = &omac_slots[h->omac_index];
    const resource_slot_t *w = &wlan_slots[h->wlan_index];
    return b->used && o->used && w->used &&
           b->generation == h->generation &&
           o->generation == h->generation &&
           w->generation == h->generation;
}

int mt7921e_resources_init(const mt7921e_resource_limits_t *limits) {
    if(limits == NULL ||
       !range_valid(limits->bss_first, limits->bss_count,
                    MT7921E_RESOURCE_BSS_SPACE) ||
       !range_valid(limits->omac_first, limits->omac_count,
                    MT7921E_RESOURCE_OMAC_SPACE) ||
       !range_valid(limits->wlan_first, limits->wlan_count,
                    MT7921E_RESOURCE_WLAN_SPACE))
        return -1;

    uint64_t flags = spin_lock_irqsave(&resource_lock);
    if(resources_initialized) {
        spin_unlock_irqrestore(&resource_lock, flags);
        return -1;
    }

    memset(bss_slots, 0, sizeof(bss_slots));
    memset(omac_slots, 0, sizeof(omac_slots));
    memset(wlan_slots, 0, sizeof(wlan_slots));
    memcpy(&resource_limits, limits, sizeof(resource_limits));
    next_generation = 1U;
    resources_initialized = 1;
    spin_unlock_irqrestore(&resource_lock, flags);
    return 0;
}

static int find_free(const resource_slot_t *slots,
                     uint16_t first, uint16_t count,
                     uint16_t *index) {
    for(uint16_t i = 0; i < count; i++) {
        uint16_t candidate = (uint16_t)(first + i);
        if(!slots[candidate].used) {
            *index = candidate;
            return 0;
        }
    }
    return -1;
}

int mt7921e_resources_allocate(mt7921e_resource_handle_t *handle) {
    if(handle == NULL)
        return -1;

    uint64_t flags = spin_lock_irqsave(&resource_lock);
    if(!resources_initialized) {
        spin_unlock_irqrestore(&resource_lock, flags);
        memset(handle, 0, sizeof(*handle));
        return -1;
    }

    uint16_t bss, omac, wlan;
    if(find_free(bss_slots, resource_limits.bss_first,
                 resource_limits.bss_count, &bss) < 0 ||
       find_free(omac_slots, resource_limits.omac_first,
                 resource_limits.omac_count, &omac) < 0 ||
       find_free(wlan_slots, resource_limits.wlan_first,
                 resource_limits.wlan_count, &wlan) < 0) {
        spin_unlock_irqrestore(&resource_lock, flags);
        memset(handle, 0, sizeof(*handle));
        return -2;
    }

    /* Never wrap and reuse a generation: stale handles must stay stale. */
    uint32_t generation = next_generation;
    if(generation == 0U) {
        spin_unlock_irqrestore(&resource_lock, flags);
        memset(handle, 0, sizeof(*handle));
        return -2;
    }
    next_generation++;

    bss_slots[bss].used = 1U;
    bss_slots[bss].generation = generation;
    omac_slots[omac].used = 1U;
    omac_slots[omac].generation = generation;
    wlan_slots[wlan].used = 1U;
    wlan_slots[wlan].generation = generation;

    handle->bss_index = (uint8_t)bss;
    handle->omac_index = (uint8_t)omac;
    handle->wlan_index = wlan;
    handle->generation = generation;
    spin_unlock_irqrestore(&resource_lock, flags);
    return 0;
}

int mt7921e_resources_release(const mt7921e_resource_handle_t *handle) {
    if(handle == NULL)
        return -1;

    uint64_t flags = spin_lock_irqsave(&resource_lock);
    if(!handle_matches_locked(handle)) {
        spin_unlock_irqrestore(&resource_lock, flags);
        return -1;
    }

    bss_slots[handle->bss_index].used = 0U;
    omac_slots[handle->omac_index].used = 0U;
    wlan_slots[handle->wlan_index].used = 0U;
    bss_slots[handle->bss_index].generation = 0U;
    omac_slots[handle->omac_index].generation = 0U;
    wlan_slots[handle->wlan_index].generation = 0U;
    spin_unlock_irqrestore(&resource_lock, flags);
    return 0;
}

int mt7921e_resources_valid(const mt7921e_resource_handle_t *handle) {
    uint64_t flags = spin_lock_irqsave(&resource_lock);
    int valid = handle_matches_locked(handle);
    spin_unlock_irqrestore(&resource_lock, flags);
    return valid;
}
