#ifndef DRIVERS_MMIO_H
#define DRIVERS_MMIO_H

#include <types.h>

/*
 * MMIO accessors. The volatile access performs the device transaction;
 * compiler barriers keep ordinary memory operations from crossing it.
 * Use dma_wmb()/dma_rmb() when ordering DMA descriptors with doorbells.
 */
static inline uint8_t mmio_read8(const volatile void *base, uint32_t off) {
    uint8_t v = *(const volatile uint8_t *) ((const volatile uint8_t *) base + off);
    asm volatile("" ::: "memory");
    return v;
}

static inline uint16_t mmio_read16(const volatile void *base, uint32_t off) {
    uint16_t v = *(const volatile uint16_t *) ((const volatile uint8_t *) base + off);
    asm volatile("" ::: "memory");
    return v;
}

static inline uint32_t mmio_read32(const volatile void *base, uint32_t off) {
    uint32_t v = *(const volatile uint32_t *) ((const volatile uint8_t *) base + off);
    asm volatile("" ::: "memory");
    return v;
}

static inline uint64_t mmio_read64(const volatile void *base, uint32_t off) {
    uint64_t v = *(const volatile uint64_t *) ((const volatile uint8_t *) base + off);
    asm volatile("" ::: "memory");
    return v;
}

static inline void mmio_write8(volatile void *base, uint32_t off, uint8_t v) {
    asm volatile("" ::: "memory");
    *(volatile uint8_t *) ((volatile uint8_t *) base + off) = v;
}

static inline void mmio_write16(volatile void *base, uint32_t off, uint16_t v) {
    asm volatile("" ::: "memory");
    *(volatile uint16_t *) ((volatile uint8_t *) base + off) = v;
}

static inline void mmio_write32(volatile void *base, uint32_t off, uint32_t v) {
    asm volatile("" ::: "memory");
    *(volatile uint32_t *) ((volatile uint8_t *) base + off) = v;
}

static inline void mmio_write64(volatile void *base, uint32_t off, uint64_t v) {
    asm volatile("" ::: "memory");
    *(volatile uint64_t *) ((volatile uint8_t *) base + off) = v;
}

#endif
