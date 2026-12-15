/*
 * MyOS AArch64 architecture bring-up placeholder.
 *
 * This object exists to validate the AArch64 compiler, ABI and linker path.
 * It is intentionally not a boot entry point and does not initialize hardware.
 */
__attribute__((noreturn, used))
void arm64_arch_build_stub(void) {
    for(;;)
        __asm__ volatile("wfe");
}
