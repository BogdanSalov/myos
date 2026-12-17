# Toolchain defaults for x86-64 UEFI.
CC="${CROSS_COMPILE}gcc"
LD="${CROSS_COMPILE}ld"
AS=nasm
AR="${CROSS_COMPILE}ar"
NM="${CROSS_COMPILE}nm"
READELF="${CROSS_COMPILE}readelf"
CFLAGS="-m64 -mcmodel=small"
KERNEL_CFLAGS="-mno-red-zone -mgeneral-regs-only"
ASFLAGS="-f elf64"
LDFLAGS="-m elf_x86_64 -z max-page-size=0x1000"
TRIPLE=x86_64-linux-gnu
CONFIG_DEFINE=CONFIG_ARCH_X86_64

