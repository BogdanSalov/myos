OUTPUT_FORMAT("elf64-littleaarch64")
OUTPUT_ARCH(aarch64)
ENTRY(arm64_arch_build_stub)

SECTIONS
{
    . = 0x40080000;
    .text : ALIGN(0x1000) {
        *(.text .text.*)
    }
    .rodata : ALIGN(0x1000) { *(.rodata .rodata.*) }
    .data : ALIGN(0x1000) { *(.data .data.*) }
    .bss : ALIGN(0x1000) {
        *(COMMON)
        *(.bss .bss.*)
    }
    /DISCARD/ : { *(.comment) *(.note.*) *(.eh_frame) }
}
