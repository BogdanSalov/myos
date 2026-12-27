#ifndef DRIVERS_IO_H
#define DRIVERS_IO_H

#include <arch/x86_64/cpu.h>
#include <types.h>

/*
 * x86 port I/O. Not a stand-in for MMIO: an architecture without I/O ports
 * must not fake these with memory accesses; its drivers need another transport.
 * One instruction each, so they are inline
 */
static inline uint8_t inportb(uint16_t port) {
    uint8_t v;
    asm volatile("inb %1, %0" : "=a" (v) : "Nd" (port));
    return v;
}

static inline uint16_t inportw(uint16_t port) {
    uint16_t v;
    asm volatile("inw %1, %0" : "=a" (v) : "Nd" (port));
    return v;
}

static inline uint32_t inportl(uint16_t port) {
    uint32_t v;
    asm volatile("inl %1, %0" : "=a" (v) : "Nd" (port));
    return v;
}

static inline void outportb(uint16_t port, uint8_t value) {
    asm volatile("outb %0, %1" : : "a" (value), "Nd" (port));
}

static inline void outportw(uint16_t port, uint16_t value) {
    asm volatile("outw %0, %1" : : "a" (value), "Nd" (port));
}

static inline void outportl(uint16_t port, uint32_t value) {
    asm volatile("outl %0, %1" : : "a" (value), "Nd" (port));
}

#endif
