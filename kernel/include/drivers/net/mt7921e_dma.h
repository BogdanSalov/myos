#ifndef DRIVERS_NET_MT7921E_DMA_H
#define DRIVERS_NET_MT7921E_DMA_H

#include <types.h>
#include <drivers/pci.h>

/*
 * Highest BAR0 offset used by WFDMA and the L1 remap selector, plus the
 * register width. The 64 KiB remap aperture is at 0x40000. The caller must
 * pass the actual mapped BAR length.
 */
#define MT7921E_DMA_REQUIRED_MMIO_SIZE 0x000fe250U
#define MT7921E_DMA_RX_DATA_BUFFER_SIZE 4096U
#define MT7921E_DMA_RX_DATA_COUNT 1536U

/* Acquire PCIe driver ownership and verify WFSYS readiness; no DMA enable. */
int mt7921e_power_init(volatile void *mmio, size_t mmio_size);
/* Match mt7921e_mcu_init(): acquire TOP_LPCR ownership after WFDMA start. */
int mt7921e_mcu_driver_own(void);
/* Return ownership to firmware when probe aborts before DMA is started. */
int mt7921e_power_release(volatile void *mmio, size_t mmio_size);
/* Prepare pre-firmware rings; rejects active WFDMA and never starts DMA. */
int mt7921e_dma_prepare(pci_dev_t *dev,volatile void *mmio, size_t mmio_size);
/* Poll ROM MCU power-on and post-download N9 ready state. */
int mt7921e_wait_firmware_power(uint32_t timeout_ms);
int mt7921e_wait_firmware_ready(uint32_t timeout_ms);
/* Enable WFDMA RX/TX after PCI bus mastering and ring setup. */
int mt7921e_dma_start(void);
/* Receive and aggregation settings of the MAC, once the firmware runs. */
int mt7921e_mac_setup(void);
/* Disable both WFDMA directions and wait until hardware reports idle. */
int mt7921e_dma_stop(void);
/* Initialization-only WFDMA0/DMASHDL reset; leaves DMA disabled. */
int mt7921e_dma_reset(void);
int mt7921e_dma_release(void);
int mt7921e_dma_is_prepared(void);

/*
 * Nonzero firmware_download selects FWDL; zero selects MCU-WM.
 * Submit/reclaim and RX polling are single-consumer APIs until driver locking
 * and interrupt/worker handling are added.
 */
int mt7921e_dma_tx_submit(int firmware_download, const void *data,
                          size_t length);
unsigned mt7921e_dma_tx_reclaim(int firmware_download);

/* Connac2 data TX: caller supplies a 32-byte TXD and a complete 802.11 MPDU. */
int mt7921e_dma_data_tx_submit(const void *txd, size_t txd_length,
                               const void *frame, size_t frame_length);
unsigned mt7921e_dma_data_tx_reclaim(void);

/*
 * Poll/copy one MCU event:
 *  1 = event copied, 0 = no event ready, -1 = invalid input/descriptor,
 * -2 = destination too small; *length is set to the required size and the
 *      event remains queued for a retry.
 */
int mt7921e_dma_rx_poll(void *buffer, size_t capacity, size_t *length);
#define MT7921E_RX_CIPHER_CCMP 4U

typedef struct {
    uint8_t cipher_mode;
    uint8_t key_id;
    uint8_t decrypted;
    uint64_t packet_number;
} mt7921e_dma_rx_security_t;

enum mt7921e_rx_packet_type {
    MT7921E_RX_OTHER,
    MT7921E_RX_MPDU,
    MT7921E_RX_EVENT
};

enum mt7921e_rx_packet_type mt7921e_rx_packet_type(const void *packet, size_t length);
/* The MPDU view borrows storage from the raw packet. */
int mt7921e_rx_decode(const void *packet, size_t length, const uint8_t **mpdu,
                      size_t *mpdu_length, int8_t *rssi_dbm, uint8_t *channel,
                      mt7921e_dma_rx_security_t *security);

/*
 * Extended RX poll returns Connac2 security metadata and the PN carried by
 * RXD group 1. packet_number is valid only for hardware-decrypted CCMP frames.
 */
int mt7921e_dma_rx_data_poll_ex(void *frame, size_t capacity,
                                size_t *frame_length, int8_t *rssi_dbm,
                                uint8_t *channel,
                                mt7921e_dma_rx_security_t *security);
/* Single-consumer batched RX: flush at the end of every poll pass. */
int mt7921e_dma_rx_data_poll_batch(void *frame, size_t capacity,
                                   size_t *frame_length, int8_t *rssi_dbm,
                                   uint8_t *channel, mt7921e_dma_rx_security_t *security);
void mt7921e_dma_rx_data_flush(void);
/*
 * Poll one normal RX data MPDU after decoding the Connac2 RXD prefix.
 * channel is the RXD channel code; values >180 encode 6 GHz channels.
 * Returns 1 for a copied MPDU, 0 when empty, -1 for malformed input,
 * or -2 when capacity is too small (frame_length receives required size).
 */
int mt7921e_dma_rx_data_poll(void *frame, size_t capacity,
                             size_t *frame_length, int8_t *rssi_dbm,
                             uint8_t *channel);

#endif
