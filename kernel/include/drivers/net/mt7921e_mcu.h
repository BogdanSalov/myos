#ifndef DRIVERS_NET_MT7921E_MCU_H
#define DRIVERS_NET_MT7921E_MCU_H

#include <types.h>

#define MT7921E_MCU_TXD_SIZE 64U
#define MT7921E_MCU_UNI_TXD_SIZE 48U
#define MT7921E_MCU_RXD_SIZE 36U
#define MT7921E_MCU_MAX_PAYLOAD 4032U

#define MT7921E_MCU_F_QUERY 0x01U
#define MT7921E_MCU_F_SET   0x02U

#define MT7921E_MCU_TIMEOUT_DEFAULT_MS 2000U

typedef struct {
    uint8_t sequence;
    uint8_t event_id;
    uint8_t ext_event_id;
    uint8_t source;
    const uint8_t *payload;
    size_t payload_length;
} mt7921e_mcu_event_t;

typedef struct {
    uint8_t mac_address[6];
    uint8_t has_mac_address;
    uint8_t has_phy;
    uint8_t ht;
    uint8_t vht;
    uint8_t band_5ghz;
    uint8_t max_bandwidth;
    uint8_t spatial_streams;
    uint8_t dbdc;
    uint8_t tx_ldpc;
    uint8_t rx_ldpc;
    uint8_t tx_stbc;
    uint8_t rx_stbc;
    uint8_t hardware_path;
    uint8_t he;
    uint8_t has_chip_cap;
    uint64_t chip_cap;
} mt7921e_mcu_capabilities_t;

/*
 * Build a Connac2 long-format MCU command packet.
 * The output buffer includes the 8-DWORD hardware TX descriptor and the
 * 32-byte MCU command header, followed by the caller's payload.
 * Returns total packet length, or -1 for invalid arguments/capacity.
 */
int mt7921e_mcu_build_command(void *output, size_t capacity,
                              uint8_t command, uint8_t ext_command,
                              uint8_t sequence, uint8_t flags,
                              const void *payload, size_t payload_length);

/*
 * Send one command over the MCU-WM WFDMA queue and wait for the matching
 * sequence response. Calls are serialized; response_length is mandatory.
 * Returns 0, -1 on timeout/transport failure, or -2 if the response is too big.
 */
/* Query and validate the NIC capability TLV response from firmware. */
int mt7921e_mcu_get_capabilities(mt7921e_mcu_capabilities_t *capabilities);

/* Build the Connac2 CHANNEL_SWITCH request for a 20 MHz primary channel. */
#define MT7921E_MCU_CHANNEL_SWITCH_PAYLOAD_SIZE 76U
int mt7921e_mcu_build_channel_switch(
    void *output, size_t capacity, uint8_t band, uint8_t channel,
    uint8_t spatial_streams);
int mt7921e_mcu_build_channel_width(void *,size_t,uint8_t band,uint8_t channel,
                                    uint8_t center,uint8_t spatial_streams);
int mt7921e_mcu_set_channel_width(uint8_t band,uint8_t channel,uint8_t center,
                                  uint8_t spatial_streams,uint32_t timeout_ms);
int mt7921e_mcu_set_channel(uint8_t band, uint8_t channel,
                            uint8_t spatial_streams, uint32_t timeout_ms);
/* Initialize the RX path on a passive-safe 2.4 GHz home channel. */
int mt7921e_mcu_set_rx_path(uint8_t band, uint8_t channel,
                            uint8_t spatial_streams, uint32_t timeout_ms);
/* Install the selected regulatory domain for bands reported by firmware. */
int mt7921e_mcu_set_channel_domain(const char country[2], int band_5ghz, uint32_t timeout_ms);
int mt7921e_mcu_init_scan_interface(const uint8_t mac[6], uint32_t timeout_ms);

int mt7921e_mcu_send_uni(uint8_t command_id, uint8_t flags,
                         const void *payload, size_t payload_length,
                         uint32_t timeout_ms);
int mt7921e_mcu_send_no_response(uint8_t command, uint8_t ext_command,
                                 uint8_t flags, const void *payload,
                                 size_t payload_length,
                                 uint32_t timeout_ms);

int mt7921e_mcu_send(uint8_t command, uint8_t ext_command, uint8_t flags,
                    const void *payload, size_t payload_length,
                    void *response, size_t response_capacity,
                    size_t *response_length, uint32_t timeout_ms);

/*
 * Read the oldest unsolicited firmware event. packet_buffer receives the
 * complete raw event and event->payload points inside that caller buffer.
 * Returns 1 for an event, 0 if the queue is empty, -1 on invalid arguments,
 * or -2 when packet_capacity is too small (the event remains queued).
 */
/* Read at most budget RX descriptors. Returns 1 if both MCU rings drained. */
int mt7921e_mcu_poll_events(int budget);
/* Number of unsolicited events dropped because the bounded queue was full. */
uint32_t mt7921e_mcu_event_dropped(void);
int mt7921e_mcu_rx_event(const void *packet, size_t length);
uint8_t mt7921e_mcu_scan_done_sequence(void);

int mt7921e_mcu_event_read(mt7921e_mcu_event_t *event,
                           void *packet_buffer, size_t packet_capacity,
                           size_t *packet_length);

/* Decode one Connac2 event packet beginning with its 36-byte RX header. */
int mt7921e_mcu_decode_event(const void *packet, size_t packet_length,
                             mt7921e_mcu_event_t *event);

#endif
