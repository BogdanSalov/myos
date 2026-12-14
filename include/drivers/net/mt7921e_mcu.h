#ifndef DRIVERS_NET_MT7921E_MCU_H
#define DRIVERS_NET_MT7921E_MCU_H

#include <types.h>

#define MT7921E_MCU_TXD_SIZE 80U
#define MT7921E_MCU_RXD_SIZE 56U
#define MT7921E_MCU_MAX_PAYLOAD 4016U

#define MT7921E_MCU_F_QUERY 0x01U
#define MT7921E_MCU_F_SET   0x02U
#define MT7921E_MCU_F_ACK   0x04U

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
 * 48-byte MCU command header, followed by the caller's payload.
 * Returns total packet length, or -1 for invalid arguments/capacity.
 */
int mt7921e_mcu_build_command(void *output, size_t capacity,
                              uint8_t command, uint8_t ext_command,
                              uint8_t sequence, uint8_t flags,
                              const void *payload, size_t payload_length);

/*
 * Decode a Connac2 MCU event packet received from the WFDMA event ring.
 * The input starts at the 56-byte MCU RX descriptor/header.
 * Returns 0 on success, -1 for malformed or unsupported packets.
 */
int mt7921e_mcu_decode_event(const void *packet, size_t packet_length,
                             mt7921e_mcu_event_t *event);

#endif
