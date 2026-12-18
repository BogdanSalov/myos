#ifndef DRIVERS_NET_MT7921E_RESOURCES_H
#define DRIVERS_NET_MT7921E_RESOURCES_H

#include <types.h>

#define MT7921E_WTBL_INTERFACE_LAST 19U

/*
 * MyOS resource ownership for one non-MLO MT7921 station interface.
 *
 * MT7921 has four BSS/interface slots. For the non-MLO station profile,
 * OMAC index equals BSS index and the interface WTBL index is 19 - BSS index.
 * Peer WTBL entries are allocated separately; index 0 is global, 14/15 are
 * unavailable, and 16..19 belong to the four interfaces.
 */
#define MT7921E_RESOURCE_BSS_SPACE 4U
#define MT7921E_RESOURCE_WLAN_SPACE 20U

typedef struct {
    uint16_t bss_first;
    uint16_t bss_count;
    uint16_t station_wlan_first;
    uint16_t station_wlan_count;
} mt7921e_resource_limits_t;

typedef struct {
    uint8_t bss_index;
    uint8_t omac_index;
    uint16_t interface_wlan_index;
    uint16_t station_wlan_index;
    uint32_t generation;
} mt7921e_resource_handle_t;

/* Initialize once with a validated BSS range and peer-WTBL subrange. */
int mt7921e_resources_init(const mt7921e_resource_limits_t *limits);

/* Initialize the validated non-MLO station profile used by MT7921E. */
int mt7921e_resources_init_station_profile(void);

/* Atomically allocate BSS/OMAC/interface-WTBL mapping and one peer WTBL slot.
 * Returns 0, -1 for invalid/uninitialized state, -2 when resources are busy.
 */
int mt7921e_resources_allocate(mt7921e_resource_handle_t *handle);
int mt7921e_resources_release(const mt7921e_resource_handle_t *handle);

/* True only when every index still belongs to this exact generation. */
int mt7921e_resources_valid(const mt7921e_resource_handle_t *handle);

#endif
