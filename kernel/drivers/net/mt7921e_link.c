/*
 * Supervision of an established link (see the header). Kept apart from the
 * driver so test/mt7921e-wpa2-test.c runs it without the hardware.
 */
#include <drivers/net/mt7921e_link.h>

void mt7921e_link_start(mt7921e_link_t *link, uint64_t now) {
    link->heard = now;
    link->probe_at = 0;
    link->probes = 0;
    link->armed = 0;
}

void mt7921e_link_heard(mt7921e_link_t *link, uint64_t now, int beacon) {
    link->heard = now;
    link->probes = 0;
    if(beacon)
        link->armed = 1;
}

void mt7921e_link_suspect(mt7921e_link_t *link, uint64_t now) {
    if(link->probes == 0 && now >= MT7921E_LINK_QUIET_NS)
        link->heard = now - MT7921E_LINK_QUIET_NS;
}

mt7921e_link_verdict_t mt7921e_link_check(mt7921e_link_t *link, uint64_t now, int away) {
    if(away) {
        link->heard = now;
        link->probes = 0;
        return MT7921E_LINK_OK;
    }
    /* A frame may have been heard after the caller took the time. */
    if(now < link->heard || now - link->heard < MT7921E_LINK_QUIET_NS)
        return MT7921E_LINK_OK;
    if(link->probes && now < link->probe_at)
        return MT7921E_LINK_OK;
    if(link->probes < MT7921E_LINK_PROBES) {
        link->probes++;
        link->probe_at = now + MT7921E_LINK_PROBE_NS;
        return MT7921E_LINK_PROBE;
    }
    if(link->armed)
        return MT7921E_LINK_LOST;
    link->heard = now;
    link->probes = 0;
    return MT7921E_LINK_OK;
}
