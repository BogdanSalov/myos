#ifndef DRIVERS_NET_MT7921E_MCU_H
#define DRIVERS_NET_MT7921E_MCU_H

#include <types.h>

#define MT7921E_MCU_TXD_SIZE 64U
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
 * Decode a Connac2 MCU event packet received from the WFDMA event ring.
 * The input starts at the 36-byte MCU RX descriptor/header.
 * Returns 0 on success, -1 for malformed or unsupported packets.
 */
/*
 * Send one command over the MCU-WM WFDMA queue and wait for the matching
 * sequence response. Calls are serialized; response_length is mandatory.
 * Returns 0, -1 on timeout/transport failure, or -2 if the response is too big.
 */
int mt7921e_mcu_send(uint8_t command, uint8_t ext_command, uint8_t flags,
                    const void *payload, size_t payload_length,
                    void *response, size_t response_capacity,
                    size_t *response_length, uint32_t timeout_ms);

int mt7921e_mcu_decode_event(const void *packet, size_t packet_length,
                             mt7921e_mcu_event_t *event);

#endif
