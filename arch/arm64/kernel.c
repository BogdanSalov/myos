/*
 * First executable MyOS AArch64 kernel stage.
 *
 * QEMU virt exposes a PL011 UART at 0x09000000. Keep this bootstrap standalone:
 * no allocator, MMU, interrupt controller, or common x86 HAL is assumed yet.
 */
#include <stdint.h>
#include <arch/arm64/exception.h>

#define PL011_BASE       0x09000000UL
#define UART_DR          0x00
#define UART_FR          0x18
#define UART_IBRD        0x24
#define UART_FBRD        0x28
#define UART_LCR_H       0x2c
#define UART_CR          0x30
#define UART_IMSC        0x38
#define UART_ICR         0x44

#define UART_FR_TXFF     (1u << 5)
#define UART_CR_UARTEN   (1u << 0)
#define UART_CR_TXE      (1u << 8)
#define UART_CR_RXE      (1u << 9)

static volatile uint32_t *const uart =
    (volatile uint32_t *)PL011_BASE;

static void uart_write(uint32_t reg, uint32_t value) {
    uart[reg / sizeof(uint32_t)] = value;
}

static uint32_t uart_read(uint32_t reg) {
    return uart[reg / sizeof(uint32_t)];
}

static void uart_init(void) {
    /* QEMU virt's PL011 reference clock is 24 MHz. */
    uart_write(UART_CR, 0);
    uart_write(UART_IBRD, 13);
    uart_write(UART_FBRD, 1);
    uart_write(UART_LCR_H, (3u << 5) | (1u << 4)); /* 8N1, FIFO enabled */
    uart_write(UART_IMSC, 0);
    uart_write(UART_ICR, 0x7ff);
    uart_write(UART_CR, UART_CR_UARTEN | UART_CR_TXE | UART_CR_RXE);
}

static void uart_putc(char c) {
    if(c == '\n')
        uart_putc('\r');

    while(uart_read(UART_FR) & UART_FR_TXFF)
        __asm__ volatile("yield" ::: "memory");

    uart_write(UART_DR, (uint32_t)(unsigned char)c);
}

void arm64_uart_puts(const char *s) {
    while(*s)
        uart_putc(*s++);
}

void arm64_uart_puthex(uint64_t value) {
    static const char digits[] = "0123456789abcdef";
    for(int shift = 60; shift >= 0; shift -= 4)
        uart_putc(digits[(value >> shift) & 0xfu]);
}

__attribute__((noreturn))
void arm64_kernel_main(void) {
    uart_init();
    arm64_exception_init();
    arm64_uart_puts("\nMyOS ARM64: boot entry reached\n");
    arm64_uart_puts("MyOS ARM64: running at EL1, MMU not enabled\n");
    arm64_uart_puts("MyOS ARM64: VBAR_EL1 exception vectors installed\n");

    /* Exercise the synchronous exception entry/return path once at boot. */
    __asm__ volatile("svc #0" ::: "memory");
    arm64_uart_puts("MyOS ARM64: exception return path verified\n");

    for(;;)
        __asm__ volatile("wfe" ::: "memory");
}
