#ifndef DRIVERS_NET_MT7921E_REGDOM_H
#define DRIVERS_NET_MT7921E_REGDOM_H

#include <drivers/net/mt7921e.h>

/* IEEE80211_CHAN_* values used by Connac2 SET_CHAN_DOMAIN. */
#define MT7921E_CHAN_NO_IR (1U << 1)
#define MT7921E_CHAN_RADAR (1U << 3)
#define MT7921E_CHAN_INDOOR (1U << 9)

typedef struct {
    mt7921e_scan_channel_t channel;
    uint16_t flags;
} mt7921e_reg_channel_t;

size_t mt7921e_reg_channels(const char country[2], int band_5ghz,
                            mt7921e_reg_channel_t *out);
int mt7921e_reg_channel(const char country[2], int band_5ghz,
                         mt7921e_scan_channel_t channel);
/* For a channel on which a scan has heard the access point. */
int mt7921e_reg_can_connect(const char country[2], int band_5ghz,
                             mt7921e_scan_channel_t channel);

#endif
