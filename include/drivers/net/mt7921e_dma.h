#ifndef DRIVERS_NET_MT7921E_DMA_H
#define DRIVERS_NET_MT7921E_DMA_H

#include <types.h>

/* Prepare MT7921E pre-firmware WFDMA rings; does not enable DMA or bus mastering. */
int mt7921e_dma_prepare(volatile void *mmio);
void mt7921e_dma_release(void);
int mt7921e_dma_is_prepared(void);

/* Nonzero firmware_download selects FWDL; zero selects MCU-WM.
 * Submit/reclaim and RX polling are currently single-consumer APIs; callers
 * must serialize access until the driver's IRQ/worker locking is introduced.
 */
int mt7921e_dma_tx_submit(int firmware_download, const void *data,
                          size_t length);
unsigned mt7921e_dma_tx_reclaim(int firmware_download);

/* Poll/copy one MCU event: 1 = event, 0 = not ready, -1 = invalid arguments. */
int mt7921e_dma_rx_poll(void *buffer, size_t capacity, size_t *length);

#endif
