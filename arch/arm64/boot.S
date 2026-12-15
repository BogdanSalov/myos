/*
 * Minimal AArch64 entry for QEMU virt.
 *
 * QEMU's generic loader starts this ELF at _start. The CPU may enter at EL2
 * (the usual QEMU virt reset state) or EL1. Drop EL2 to EL1 when necessary,
 * establish a private stack, clear BSS, then call the C bootstrap.
 */
.section .text.boot, "ax"
.align  7
.global _start
.type _start, %function
_start:
    mrs     x0, CurrentEL
    cmp     x0, #0x8
    b.ne    1f

    /* Configure EL1 as AArch64 and return to EL1h with all exceptions masked. */
    mov     x0, #0x80000000
    msr     hcr_el2, x0

    /* Permit EL1 access to the physical counter and physical timer. */
    mov     x0, #3
    msr     cnthctl_el2, x0
    msr     cntvoff_el2, xzr

    mov     x0, #0x3c5
    msr     spsr_el2, x0
    adr     x0, 1f
    msr     elr_el2, x0
    isb
    eret

1:
    msr     daifset, #0xf
    ldr     x0, =__stack_top
    mov     sp, x0

    /* The ELF loader does not promise to zero the kernel's BSS. */
    ldr     x0, =__bss_start
    ldr     x1, =__bss_end
2:
    cmp     x0, x1
    b.hs    3f
    str     xzr, [x0], #8
    b       2b

3:
    bl      arm64_kernel_main
4:
    wfe
    b       4b

.size _start, . - _start
.section .note.GNU-stack, "", %progbits
