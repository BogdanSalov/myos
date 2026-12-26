# Toolchain defaults for x86-64 UEFI. LLVM_DIR and LLVM_SUFFIX: tools/configure.sh --llvm
CC="${LLVM_DIR}clang${LLVM_SUFFIX}"
LD="${LLVM_DIR}ld.lld${LLVM_SUFFIX}"
AS=nasm
AR="${LLVM_DIR}llvm-ar${LLVM_SUFFIX}"
NM="${LLVM_DIR}llvm-nm${LLVM_SUFFIX}"
READELF="${LLVM_DIR}llvm-readelf${LLVM_SUFFIX}"
# The target of the programs; the kernel has its own, without an operating system
TRIPLE=x86_64-linux-musl
CFLAGS="-m64 -mcmodel=small"
KERNEL_CFLAGS="--target=x86_64-unknown-none-elf -mno-red-zone -mgeneral-regs-only"
ASFLAGS="-f elf64"
LDFLAGS="-m elf_x86_64 -z max-page-size=0x1000"
CONFIG_DEFINE=CONFIG_ARCH_X86_64
