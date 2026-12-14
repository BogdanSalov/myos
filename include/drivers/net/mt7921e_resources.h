#ifndef DRIVERS_NET_MT7921E_RESOURCES_H
#define DRIVERS_NET_MT7921E_RESOURCES_H

#include <types.h>

/*
 * MyOS-owned allocator for firmware-visible MT7921 BSS/OMAC/WTBL identifiers.
 *
 * The limits are supplied by a chip/firmware resource profile after capability
 * validation. This module deliberately does not guess how many entries the
 * silicon reserves for firmware, broadcast, multicast, or internal stations.
 */
#define MT7921E_RESOURCE_BSS_SPACE    4U
#define MT7921E_RESOURCE_OMAC_SPACE  64U
#define MT7921E_RESOURCE_WLAN_SPACE  20U

typedef struct {
    uint16_t bss_first;
    uint16_t bss_count;
    uint16_t omac_first;
    uint16_t omac_count;
    uint16_t interface_wlan_first;
    uint16_t interface_wlan_count;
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

/* Initialize once with validated, non-overlapping firmware resource ranges. */
int mt7921e_resources_init(const mt7921e_resource_limits_t *limits);

/* Allocate/release one atomic BSS + OMAC + interface-WLAN + peer-WLAN bundle.
 * Returns 0, -1 for invalid/uninitialized state, -2 when resources are busy.
 */
int mt7921e_resources_allocate(mt7921e_resource_handle_t *handle);
int mt7921e_resources_release(const mt7921e_resource_handle_t *handle);

/* True only when every index still belongs to this exact generation. */
int mt7921e_resources_valid(const mt7921e_resource_handle_t *handle);

#endif
