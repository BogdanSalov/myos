#ifndef DRIVERS_NET_MT7921E_LINK_H
#define DRIVERS_NET_MT7921E_LINK_H

#include <types.h>

/*
 * Is the joined access point still there? Every frame of it counts as a sign
 * of life (beacons come about ten times a second); after a silence it is
 * asked with directed probe requests, and one that answers none is gone.
 *
 * Losing the link needs proof that beacons or probe responses of this access
 * point do reach the host: until the first one, silence means nothing.
 * Pure state, no locks or clock: the driver serializes the calls.
 */
#define MT7921E_LINK_QUIET_NS     2000000000ULL  /* silence before the first probe */
#define MT7921E_LINK_PROBE_NS      300000000ULL  /* between probes */
#define MT7921E_LINK_PROBES       5U

typedef enum {
    MT7921E_LINK_OK = 0,
    MT7921E_LINK_PROBE,         /* send a directed probe request now */
    MT7921E_LINK_LOST,
} mt7921e_link_verdict_t;

typedef struct {
    uint64_t heard;             /* time of the last sign of life */
    uint64_t probe_at;          /* next probe, or the verdict */
    uint8_t probes;             /* sent since then */
    uint8_t armed;              /* a beacon or probe response was heard */
} mt7921e_link_t;

void mt7921e_link_start(mt7921e_link_t *link, uint64_t now);
/* beacon: the frame was a beacon or a probe response */
void mt7921e_link_heard(mt7921e_link_t *link, uint64_t now, int beacon);
/* The firmware reports missing beacons: probe without waiting out the silence */
void mt7921e_link_suspect(mt7921e_link_t *link, uint64_t now);
/* away: the radio is on other channels (a scan), silence does not count */
mt7921e_link_verdict_t mt7921e_link_check(mt7921e_link_t *link, uint64_t now, int away);

#endif
