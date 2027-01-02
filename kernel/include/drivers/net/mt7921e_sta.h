#ifndef DRIVERS_NET_MT7921E_STA_H
#define DRIVERS_NET_MT7921E_STA_H

#include <types.h>
#include <net/netdev.h>
#include <proc/mutex.h>
#include <shared/net/wireless.h>
#include <drivers/net/mt7921e.h>
#include <drivers/net/mt7921e_dma.h>

/*
 * The station: one association with an access point, from the first
 * authentication frame to the end of the link.
 *
 * The state belongs to the holder of mt7921e_control: a program that connects or
 * disconnects sleeps for it, the net thread (frames, timers) tries and comes back
 * later. Commands to the firmware are sent under it too, one at a time. Only
 * sending data and asking for the status work without it.
 */
extern mutex_t mt7921e_control;

typedef struct {
    uint8_t generation;         /* the newest Wi-Fi to use: 4, 5 or 6 */
    uint8_t wpa3;
    char country[2];
} mt7921e_sta_settings_t;

void mt7921e_sta_init(netdev_t *dev, const mt7921e_mcu_capabilities_t *capabilities,
                      const mt7921e_sta_settings_t *settings);

/* From programs; they take mt7921e_control. */
int mt7921e_sta_connect(const wifi_connect_request_t *request);
int mt7921e_sta_disconnect(void);

int mt7921e_sta_xmit(netbuf_t *nb);
void mt7921e_sta_status(wifi_connect_status_t *status);
int mt7921e_sta_port_open(void);

/* From the net thread, with mt7921e_control held. */
void mt7921e_sta_worker(uint64_t now);
/* A data or control frame; it may be changed. */
void mt7921e_sta_receive(uint8_t *frame, size_t length, const mt7921e_dma_rx_security_t *security);
/* A management frame; also in the middle of a command to the firmware. */
void mt7921e_sta_management(const uint8_t *frame, size_t length,
                            const mt7921e_dma_rx_security_t *security);

#endif
