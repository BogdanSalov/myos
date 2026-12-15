#include <arch/arm64/exception.h>

extern void arm64_uart_puts(const char *s);
extern void arm64_uart_puthex(uint64_t value);

#define ESR_EC(esr) (((esr) >> 26) & 0x3fu)
#define ESR_EC_SVC64 0x15u

static void exception_fatal(const char *kind,
                            const struct arm64_exception_frame *frame) {
    arm64_uart_puts("\nMyOS ARM64: fatal ");
    arm64_uart_puts(kind);
    arm64_uart_puts(" exception\n  vector=");
    arm64_uart_puthex(frame->vector);
    arm64_uart_puts(" ELR=");
    arm64_uart_puthex(frame->elr);
    arm64_uart_puts(" ESR=");
    arm64_uart_puthex(frame->esr);
    arm64_uart_puts(" FAR=");
    arm64_uart_puthex(frame->far);
    arm64_uart_puts(" SPSR=");
    arm64_uart_puthex(frame->spsr);
    arm64_uart_puts("\n");

    for(;;)
        __asm__ volatile("wfe" ::: "memory");
}

void arm64_exception_init(void) {
    extern char arm64_vectors[];
    uintptr_t address = (uintptr_t)arm64_vectors;

    /* VBAR_EL1 must be aligned to 2 KiB. */
    if(address & 0x7ffu) {
        arm64_uart_puts("MyOS ARM64: invalid VBAR alignment\n");
        for(;;)
            __asm__ volatile("wfe" ::: "memory");
    }

    __asm__ volatile(
        "msr vbar_el1, %0\n"
        "dsb ish\n"
        "isb\n"
        :
        : "r"(address)
        : "memory"
    );
}

void arm64_exception_dispatch(struct arm64_exception_frame *frame) {
    /*
     * Vector 4: synchronous exception from the current EL using SPx.
     * SVC #imm at EL1 is used as a controlled round-trip smoke test.
     */
    if(frame->vector == 4 && ESR_EC(frame->esr) == ESR_EC_SVC64) {
        arm64_uart_puts("MyOS ARM64: SVC exception handled, returning\n");
        frame->elr += 4;
        return;
    }

    if(frame->vector == 5)
        exception_fatal("IRQ (GIC not initialized)", frame);

    if(frame->vector == 4)
        exception_fatal("synchronous", frame);

    if(frame->vector == 6)
        exception_fatal("SError", frame);

    if(frame->vector == 7)
        exception_fatal("FIQ", frame);

    exception_fatal("unexpected vector", frame);
}
