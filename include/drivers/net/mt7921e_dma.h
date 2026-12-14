#ifndef DRIVERS_NET_MT7921E_DMA_H
#define DRIVERS_NET_MT7921E_DMA_H

/* Allocate and program the MT7921E pre-firmware WFDMA rings.
 * This does not enable PCI bus mastering or the DMA engine.
 */
int mt7921e_dma_prepare(volatile void *mmio);
void mt7921e_dma_release(void);
int mt7921e_dma_is_prepared(void);

#endif
