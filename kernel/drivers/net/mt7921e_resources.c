/*
 * MyOS-native MT7921E station resource allocator.
 *
 * Hardware mapping for the non-MLO station profile:
 *   BSS/OMAC index: 0..3, with OMAC == BSS
 *   interface WTBL: 19 - BSS index (16..19)
 *   peer WTBL:      1..13 (global WCID 0 and 14/15 are unavailable)
 *
 * The caller can restrict BSS and peer pools further, but cannot override
 * these chip-specific relationships.
 */
#include <types.h>
#include <shared/string.h>
#include <drivers/net/mt7921e_resources.h>
#include <proc/spinlock.h>

#define MT7921E_WTBL_GLOBAL_INDEX       0U
#define MT7921E_WTBL_PEER_FIRST         1U
#define MT7921E_WTBL_PEER_END          14U
#define MT7921E_WTBL_INTERFACE_FIRST   16U
#define MT7921E_WTBL_INTERFACE_LAST    19U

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
static resource_slot_t wlan_slots[MT7921E_RESOURCE_WLAN_SPACE];
static mt7921e_resource_limits_t resource_limits;
static uint32_t next_generation = 1U;
static int resources_initialized;

static int range_valid(uint16_t first, uint16_t count, uint16_t space) {
    return count != 0U && first < space &&
           count <= (uint16_t)(space - first);
}

static int handle_matches_locked(const mt7921e_resource_handle_t *h) {
    if(!resources_initialized || h == NULL || h->generation == 0U)
        return 0;
    if(h->bss_index < resource_limits.bss_first ||
       h->station_wlan_index < resource_limits.station_wlan_first)
        return 0;
    if((uint16_t)h->bss_index >=
           resource_limits.bss_first + resource_limits.bss_count ||
       h->station_wlan_index >=
           resource_limits.station_wlan_first + resource_limits.station_wlan_count)
        return 0;

    /* These identifiers are a hardware-defined mapping, not independent pools. */
    if(h->omac_index != h->bss_index ||
       h->interface_wlan_index !=
           (uint16_t)(MT7921E_WTBL_INTERFACE_LAST - h->bss_index) ||
       h->interface_wlan_index < MT7921E_WTBL_INTERFACE_FIRST ||
       h->station_wlan_index < MT7921E_WTBL_PEER_FIRST ||
       h->station_wlan_index >= MT7921E_WTBL_PEER_END)
        return 0;

    const resource_slot_t *b = &bss_slots[h->bss_index];
    const resource_slot_t *iw = &wlan_slots[h->interface_wlan_index];
    const resource_slot_t *sw = &wlan_slots[h->station_wlan_index];
    return b->used && iw->used && sw->used &&
           b->generation == h->generation &&
           iw->generation == h->generation &&
           sw->generation == h->generation;
}

int mt7921e_resources_init(const mt7921e_resource_limits_t *limits) {
    if(limits == NULL ||
       !range_valid(limits->bss_first, limits->bss_count,
                    MT7921E_RESOURCE_BSS_SPACE) ||
       !range_valid(limits->station_wlan_first, limits->station_wlan_count,
                    MT7921E_RESOURCE_WLAN_SPACE) ||
       limits->station_wlan_first < MT7921E_WTBL_PEER_FIRST ||
       limits->station_wlan_first + limits->station_wlan_count >
           MT7921E_WTBL_PEER_END)
        return -1;

    uint64_t flags = resource_lock_acquire();
    if(resources_initialized) {
        resource_lock_release(flags);
        return -1;
    }

    memset(bss_slots, 0, sizeof(bss_slots));
    memset(wlan_slots, 0, sizeof(wlan_slots));
    memcpy(&resource_limits, limits, sizeof(resource_limits));
    next_generation = 1U;
    resources_initialized = 1;
    resource_lock_release(flags);
    return 0;
}

int mt7921e_resources_init_station_profile(void) {
    const mt7921e_resource_limits_t limits = {
        .bss_first = 0U,
        .bss_count = MT7921E_RESOURCE_BSS_SPACE,
        .station_wlan_first = MT7921E_WTBL_PEER_FIRST,
        .station_wlan_count = MT7921E_WTBL_PEER_END -
                              MT7921E_WTBL_PEER_FIRST
    };
    return mt7921e_resources_init(&limits);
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

    uint64_t flags = resource_lock_acquire();
    if(!resources_initialized) {
        resource_lock_release(flags);
        memset(handle, 0, sizeof(*handle));
        return -1;
    }

    uint16_t bss, station_wlan;
    if(find_free(bss_slots, resource_limits.bss_first,
                 resource_limits.bss_count, &bss) < 0 ||
       find_free(wlan_slots, resource_limits.station_wlan_first,
                 resource_limits.station_wlan_count, &station_wlan) < 0) {
        resource_lock_release(flags);
        memset(handle, 0, sizeof(*handle));
        return -2;
    }

    uint16_t interface_wlan =
        (uint16_t)(MT7921E_WTBL_INTERFACE_LAST - bss);
    if(interface_wlan < MT7921E_WTBL_INTERFACE_FIRST ||
       interface_wlan >= MT7921E_RESOURCE_WLAN_SPACE ||
       wlan_slots[interface_wlan].used) {
        resource_lock_release(flags);
        memset(handle, 0, sizeof(*handle));
        return -2;
    }

    /* Never wrap and reuse a generation: stale handles must stay stale. */
    uint32_t generation = next_generation;
    if(generation == 0U) {
        resource_lock_release(flags);
        memset(handle, 0, sizeof(*handle));
        return -2;
    }
    next_generation++;

    bss_slots[bss].used = 1U;
    bss_slots[bss].generation = generation;
    wlan_slots[interface_wlan].used = 1U;
    wlan_slots[interface_wlan].generation = generation;
    wlan_slots[station_wlan].used = 1U;
    wlan_slots[station_wlan].generation = generation;

    handle->bss_index = (uint8_t)bss;
    handle->omac_index = (uint8_t)bss;
    handle->interface_wlan_index = interface_wlan;
    handle->station_wlan_index = station_wlan;
    handle->generation = generation;
    resource_lock_release(flags);
    return 0;
}

int mt7921e_resources_release(const mt7921e_resource_handle_t *handle) {
    if(handle == NULL)
        return -1;

    uint64_t flags = resource_lock_acquire();
    if(!handle_matches_locked(handle)) {
        resource_lock_release(flags);
        return -1;
    }

    bss_slots[handle->bss_index].used = 0U;
    wlan_slots[handle->interface_wlan_index].used = 0U;
    wlan_slots[handle->station_wlan_index].used = 0U;
    bss_slots[handle->bss_index].generation = 0U;
    wlan_slots[handle->interface_wlan_index].generation = 0U;
    wlan_slots[handle->station_wlan_index].generation = 0U;
    resource_lock_release(flags);
    return 0;
}

int mt7921e_resources_valid(const mt7921e_resource_handle_t *handle) {
    uint64_t flags = resource_lock_acquire();
    int valid = handle_matches_locked(handle);
    resource_lock_release(flags);
    return valid;
}
