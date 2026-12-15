#ifndef ARCH_ARM64_EXCEPTION_H
#define ARCH_ARM64_EXCEPTION_H

#include <stdint.h>

/*
 * Register frame created by arch/arm64/vectors.S.
 * Keep field order and offsets synchronized with the assembly entry code.
 */
struct arm64_exception_frame {
    uint64_t x[31];
    uint64_t elr;
    uint64_t spsr;
    uint64_t esr;
    uint64_t far;
    uint64_t vector;
};

void arm64_exception_init(void);
void arm64_exception_dispatch(struct arm64_exception_frame *frame);

#endif
