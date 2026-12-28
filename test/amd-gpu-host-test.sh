#!/bin/sh
# Test pure AMD parsers and ASIC profiles on the host with sanitizers.
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
amd=kernel/drivers/video/amd
${CC:-clang} -std=gnu99 -O1 -g -ffreestanding -fno-builtin \
    -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -D__MYOS_KERNEL__ -Ikernel/include -Ikernel/include/shared \
    test/amd-gpu-host-test.c "$amd/atom.c" "$amd/vfct.c" "$amd/fw_format.c" \
    "$amd/asic.c" -o "$tmp/amd-test"
"$tmp/amd-test" || { echo "AMD GPU parser test failed at line $?"; exit 1; }
echo "AMD GPU parser tests passed"

# Section GC discards hardware-only GMC discovery; DMA is replaced by the test.
${CC:-clang} -std=gnu99 -O1 -g -ffreestanding -fno-builtin \
    -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -D__MYOS_KERNEL__ -Ikernel/include -Ikernel/include/shared \
    test/amd-gpu-memory-test.c "$amd/range.c" "$amd/gpu_vm.c" "$amd/gart.c" \
    "$amd/ih_v4.c" "$amd/gmc_v9.c" "$amd/vram.c" -o "$tmp/amd-memory"
"$tmp/amd-memory" || { echo "AMD GPU resource test failed at line $?"; exit 1; }
echo "AMD GPU resource tests passed"

# MMIO is mocked: verify request/ACK, semaphore release and refusal paths.
${CC:-clang} -std=gnu99 -O1 -g -ffreestanding -fno-builtin \
    -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -D__MYOS_KERNEL__ -Ikernel/include -Ikernel/include/shared \
    test/amd-gpu-hw-test.c "$amd/tlb.c" "$amd/gfxhub_v1.c" "$amd/mmhub_v1.c" \
    -o "$tmp/amd-hw"
"$tmp/amd-hw" || { echo "AMD GPU MMIO test failed at line $?"; exit 1; }
echo "AMD GPU mock MMIO tests passed"

${CC:-clang} -std=gnu99 -O1 -g -ffreestanding -fno-builtin \
    -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -D__MYOS_KERNEL__ -Ikernel/include -Ikernel/include/shared \
    test/amd-gpu-root-test.c "$amd/gart_plan.c" "$amd/aperture.c" \
    "$amd/vmhub_root.c" "$amd/gfxhub_v1.c" "$amd/psp_protocol.c" -o "$tmp/amd-root"
"$tmp/amd-root" || { echo "AMD GPU root/PSP test failed at line $?"; exit 1; }
echo "AMD GPU root/PSP tests passed"
