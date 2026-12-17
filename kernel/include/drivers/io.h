#ifndef DRIVERS_IO_H
#define DRIVERS_IO_H

#include <arch/x86_64/cpu.h>
#include <types.h>

/*
 * x86 legacy port-I/O interface.
 *
 * This API is intentionally distinct from MMIO. Architectures without port
 * I/O must not implement these operations as fake memory accesses; drivers
 * using them need a platform/transport abstraction or an architecture guard.
 */
uint8_t inportb(uint16_t port);
uint16_t inportw(uint16_t port);
uint32_t inportl(uint16_t port);
void outportb(uint16_t port, uint8_t value);
void outportw(uint16_t port, uint16_t value);
void outportl(uint16_t port, uint32_t value);

#endif
