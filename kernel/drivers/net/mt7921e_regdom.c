#include <drivers/net/mt7921e_regdom.h>

#define CH_2G(n) {{1, (n)}, 0}
#define CH_2G_PASSIVE(n) {{1, (n)}, MT7921E_CHAN_NO_IR}
#define CH_5G(n) {{2, (n)}, MT7921E_CHAN_NO_IR}
#define CH_5G_DFS(n) {{2, (n)}, MT7921E_CHAN_NO_IR | MT7921E_CHAN_RADAR}

/* Conservative world domain: what Linux has for "00", without channel 14 and
 * without 6 GHz. */
static const mt7921e_reg_channel_t world_channels[] = {
    CH_2G(1), CH_2G(2), CH_2G(3), CH_2G(4), CH_2G(5), CH_2G(6),
    CH_2G(7), CH_2G(8), CH_2G(9), CH_2G(10), CH_2G(11),
    CH_2G_PASSIVE(12), CH_2G_PASSIVE(13),
    CH_5G(36), CH_5G(40), CH_5G(44), CH_5G(48),
    CH_5G_DFS(52), CH_5G_DFS(56), CH_5G_DFS(60), CH_5G_DFS(64),
    CH_5G_DFS(100), CH_5G_DFS(104), CH_5G_DFS(108), CH_5G_DFS(112),
    CH_5G_DFS(116), CH_5G_DFS(120), CH_5G_DFS(124), CH_5G_DFS(128),
    CH_5G_DFS(132), CH_5G_DFS(136), CH_5G_DFS(140), CH_5G_DFS(144),
    CH_5G(149), CH_5G(153), CH_5G(157), CH_5G(161), CH_5G(165)
};

#define WORLD_CHANNEL_COUNT (sizeof(world_channels) / sizeof(world_channels[0]))
_Static_assert(WORLD_CHANNEL_COUNT <= MT7921E_SCAN_MAX_CHANNELS, "world scan channel limit");

/* Linux wireless-regdb UA: 2.4 GHz ch 1–13 and non-DFS 5 GHz indoors.
 * Keep DFS channels passive. Channel 144's 20 MHz straddles the UA band edge. */
static int channel_flags(const char country[2], const mt7921e_reg_channel_t *entry) {
    if(country[0] != 'U' || country[1] != 'A')
        return entry->flags;
    if(entry->channel.band == 1U)
        return 0;
    if(entry->channel.channel == 144U)
        return -1;
    if(entry->flags & MT7921E_CHAN_RADAR)
        return entry->flags | MT7921E_CHAN_INDOOR;
    return MT7921E_CHAN_INDOOR;
}

size_t mt7921e_reg_channels(const char country[2], int band_5ghz,
                            mt7921e_reg_channel_t *out) {
    size_t count = 0;
    for(size_t i = 0; i < WORLD_CHANNEL_COUNT; i++) {
        const mt7921e_reg_channel_t *entry = &world_channels[i];
        if(entry->channel.band == 2U && !band_5ghz)
            break;
        int flags = channel_flags(country, entry);
        if(flags >= 0)
            out[count++] = (mt7921e_reg_channel_t){entry->channel, flags};
    }
    return count;
}

int mt7921e_reg_channel(const char country[2], int band_5ghz,
                         mt7921e_scan_channel_t channel) {
    if(channel.band == 2U && !band_5ghz)
        return -1;
    for(size_t i = 0; i < WORLD_CHANNEL_COUNT; i++)
        if(world_channels[i].channel.band == channel.band &&
           world_channels[i].channel.channel == channel.channel)
            return channel_flags(country, &world_channels[i]);
    return -1;
}

/*
 * A channel without own transmissions (NO-IR, radar) may be used as soon as an
 * access point sends there: it watches for radar and orders a channel switch.
 */
int mt7921e_reg_can_connect(const char country[2], int band_5ghz,
                             mt7921e_scan_channel_t channel) {
    return mt7921e_reg_channel(country, band_5ghz, channel) >= 0;
}
