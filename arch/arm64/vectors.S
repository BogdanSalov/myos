/*
 * AArch64 VBAR_EL1 vector table.
 *
 * Each architectural slot is exactly 128 bytes; the complete table is
 * 2 KiB-aligned. Entry code preserves all general-purpose registers before
 * calling C. The C frame layout is defined in include/arch/arm64/exception.h.
 */
.section .text.exceptions, "ax"
.balign 2048
.global arm64_vectors
.type arm64_vectors, %function

.macro VECTOR number
    sub     sp, sp, #288
    stp     x0,  x1,  [sp, #0]
    stp     x2,  x3,  [sp, #16]
    stp     x4,  x5,  [sp, #32]
    stp     x6,  x7,  [sp, #48]
    stp     x8,  x9,  [sp, #64]
    stp     x10, x11, [sp, #80]
    stp     x12, x13, [sp, #96]
    stp     x14, x15, [sp, #112]
    stp     x16, x17, [sp, #128]
    stp     x18, x19, [sp, #144]
    stp     x20, x21, [sp, #160]
    stp     x22, x23, [sp, #176]
    stp     x24, x25, [sp, #192]
    stp     x26, x27, [sp, #208]
    stp     x28, x29, [sp, #224]
    str     x30, [sp, #240]

    mrs     x16, elr_el1
    str     x16, [sp, #248]
    mrs     x16, spsr_el1
    str     x16, [sp, #256]
    mrs     x16, esr_el1
    str     x16, [sp, #264]
    mrs     x16, far_el1
    str     x16, [sp, #272]
    mov     x16, #\number
    str     x16, [sp, #280]
    b       arm64_exception_common
    .space  16
.endm

arm64_vectors:
    /* Current EL using SP0. */
    VECTOR 0
    VECTOR 1
    VECTOR 2
    VECTOR 3

    /* Current EL using SPx (the MyOS EL1h execution mode). */
    VECTOR 4
    VECTOR 5
    VECTOR 6
    VECTOR 7

    /* Lower EL using AArch64. */
    VECTOR 8
    VECTOR 9
    VECTOR 10
    VECTOR 11

    /* Lower EL using AArch32. */
    VECTOR 12
    VECTOR 13
    VECTOR 14
    VECTOR 15

.size arm64_vectors, . - arm64_vectors

arm64_exception_common:
    mov     x0, sp
    bl      arm64_exception_dispatch

    /* Restore the potentially adjusted return address and saved PSTATE. */
    ldr     x16, [sp, #248]
    msr     elr_el1, x16
    ldr     x16, [sp, #256]
    msr     spsr_el1, x16
    isb

    ldp     x0,  x1,  [sp, #0]
    ldp     x2,  x3,  [sp, #16]
    ldp     x4,  x5,  [sp, #32]
    ldp     x6,  x7,  [sp, #48]
    ldp     x8,  x9,  [sp, #64]
    ldp     x10, x11, [sp, #80]
    ldp     x12, x13, [sp, #96]
    ldp     x14, x15, [sp, #112]
    ldp     x16, x17, [sp, #128]
    ldp     x18, x19, [sp, #144]
    ldp     x20, x21, [sp, #160]
    ldp     x22, x23, [sp, #176]
    ldp     x24, x25, [sp, #192]
    ldp     x26, x27, [sp, #208]
    ldp     x28, x29, [sp, #224]
    ldr     x30, [sp, #240]
    add     sp, sp, #288
    eret

.section .note.GNU-stack, "", %progbits
