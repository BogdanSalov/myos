/*
 * x86 port I/O. CPU halt and interrupt control live in arch/<architecture>.
 *
 * Based on code Copyright 2016 Davide Pianca (Apache 2.0)
 */

#include <drivers/io.h>

uint8_t inportb(uint16_t port) {
    uint8_t ret;
    __asm__ volatile("inb %%dx, %%al" : "=a" (ret) : "d" (port));
    return ret;
}

void outportw(uint16_t port, uint16_t value) {
    __asm__ volatile("outw %1, %0" : : "dN" (port), "a" (value));
}

uint16_t inportw(uint16_t port) {
    uint16_t ret;
    __asm__ volatile("inw %%dx, %%ax" : "=a" (ret) : "d" (port));
    return ret;
}

void outportb(uint16_t port, uint8_t val) {
    __asm__ volatile("outb %%al, %%dx" : : "d" (port), "a" (val));
}

uint32_t inportl(uint16_t port) {
    uint32_t ret;
    __asm__ volatile("inl %%dx, %%eax" : "=a" (ret) : "d" (port));
    return ret;
}

void outportl(uint16_t port, uint32_t val) {
    __asm__ volatile("outl %%eax, %%dx" : : "d" (port), "a" (val));
}
