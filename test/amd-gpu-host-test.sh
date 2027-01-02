#!/bin/sh
# Test pure AMD parsers and ASIC profiles on the host with sanitizers.
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
amd=kernel/drivers/video/amd
${CC:-clang} -std=gnu99 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -fno-sanitize-recover=all -Ikernel/include -Ikernel/include/shared \
    test/iommu-ivhd-test.c -o "$tmp/iommu-ivhd"
"$tmp/iommu-ivhd"
echo "IOMMU IVHD entry parser tests passed"
${CC:-clang} -std=gnu99 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -fno-sanitize-recover=all -Ikernel/include/shared \
    test/iommu-amd-control-test.c -o "$tmp/iommu-amd-control"
"$tmp/iommu-amd-control"
echo "AMD IOMMU ownership regression tests passed"
${CC:-clang} -std=gnu99 -g -fno-builtin -Wall -Wextra -Werror -fsanitize=address,undefined \
    -fno-sanitize-recover=all -D__MYOS_KERNEL__ -Ikernel/include -Ikernel/include/shared \
    test/iommu-amd-unit-test.c -o "$tmp/iommu-amd-unit"
"$tmp/iommu-amd-unit"
echo "AMD IOMMU unit model tests passed"
# Compile every driver translation unit using the real kernel headers.
# This catches integration errors outside the subset linked by host tests.
for source in "$amd"/*/*.c; do
    ${CC:-clang} -std=gnu99 -ffreestanding -fno-builtin -Wall -Wextra -Werror \
        -fsyntax-only -D__MYOS_KERNEL__ -Ikernel/include -Ikernel/include/shared \
        -I"$amd" "$source"
done
echo "AMD GPU syntax checks passed"
${CC:-clang} -std=gnu99 -O1 -g -ffreestanding -fno-builtin \
    -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$amd" -D__MYOS_KERNEL__ -Ikernel/include -Ikernel/include/shared \
    test/amd-gpu-host-test.c "$amd/bios/atom.c" "$amd/bios/vfct.c" "$amd/firmware/fw_format.c" \
    "$amd/core/asic.c" -o "$tmp/amd-test"
"$tmp/amd-test" || { echo "AMD GPU parser test failed at line $?"; exit 1; }
echo "AMD GPU parser tests passed"

# Section GC discards hardware-only GMC discovery; DMA is replaced by the test.
${CC:-clang} -std=gnu99 -O1 -g -ffreestanding -fno-builtin \
    -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -I"$amd" -D__MYOS_KERNEL__ -Ikernel/include -Ikernel/include/shared \
    test/amd-gpu-memory-test.c "$amd/memory/range.c" "$amd/memory/gpu_vm.c" "$amd/memory/gart.c" \
    "$amd/irq/ih_v4.c" "$amd/irq/ih_drain.c" "$amd/memory/gmc_v9.c" "$amd/memory/vram.c" -o "$tmp/amd-memory"
"$tmp/amd-memory" || { echo "AMD GPU resource test failed at line $?"; exit 1; }
echo "AMD GPU resource tests passed"

# MMIO is mocked: verify request/ACK, semaphore release and refusal paths.
${CC:-clang} -std=gnu99 -O1 -g -ffreestanding -fno-builtin \
    -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$amd" -D__MYOS_KERNEL__ -Ikernel/include -Ikernel/include/shared \
    test/amd-gpu-hw-test.c "$amd/vmhub/tlb.c" "$amd/vmhub/gfxhub_v1.c" "$amd/vmhub/mmhub_v1.c" \
    -o "$tmp/amd-hw"
"$tmp/amd-hw" || { echo "AMD GPU MMIO test failed at line $?"; exit 1; }
echo "AMD GPU mock MMIO tests passed"

${CC:-clang} -std=gnu99 -O1 -g -ffreestanding -fno-builtin \
    -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$amd" -D__MYOS_KERNEL__ -Ikernel/include -Ikernel/include/shared \
    test/amd-gpu-root-test.c "$amd/memory/gart_plan.c" "$amd/vmhub/aperture.c" \
    "$amd/vmhub/vmhub_root.c" "$amd/vmhub/gfxhub_v1.c" "$amd/psp/psp_protocol.c" -o "$tmp/amd-root"
"$tmp/amd-root" || { echo "AMD GPU root/PSP test failed at line $?"; exit 1; }
echo "AMD GPU root/PSP tests passed"

${CC:-clang} -std=gnu99 -O1 -g -ffreestanding -fno-builtin \
    -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$amd" -D__MYOS_KERNEL__ -Ikernel/include -Ikernel/include/shared \
    test/amd-gpu-context-test.c "$amd/vmhub/context_test.c" "$amd/vmhub/gfxhub_v1.c" \
    "$amd/core/lifecycle.c" -o "$tmp/amd-context"
"$tmp/amd-context" || { echo "AMD GPU context test failed at line $?"; exit 1; }
echo "AMD GPU context/lifecycle tests passed"

${CC:-clang} -std=gnu99 -O1 -g -ffreestanding -fno-builtin \
    -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$amd" -D__MYOS_KERNEL__ -Ikernel/include -Ikernel/include/shared \
    test/amd-gpu-ih-test.c "$amd/irq/ih_active.c" "$amd/irq/ih_config.c" \
    "$amd/irq/ih_drain.c" "$amd/irq/ih_v4.c" "$amd/core/lifecycle.c" -o "$tmp/amd-ih"
"$tmp/amd-ih" || { echo "AMD GPU IH test failed at line $?"; exit 1; }
echo "AMD GPU IH activation and fault tests passed"

${CC:-clang} -std=gnu99 -O1 -g -ffreestanding -fno-builtin \
    -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$amd" -D__MYOS_KERNEL__ -Ikernel/include -Ikernel/include/shared \
    test/amd-gpu-sdma-test.c "$amd/sdma/ring.c" "$amd/sdma/packets.c" \
    "$amd/sdma/test_job.c" "$amd/memory/bo.c" "$amd/sdma/ring_config.c" "$amd/memory/gpu_vm.c" "$amd/memory/range.c" \
    "$amd/memory/gart.c" "$amd/core/lifecycle.c" "$amd/firmware/fw_format.c" \
    "$amd/firmware/sdma_format.c" -o "$tmp/amd-sdma"
"$tmp/amd-sdma" || { echo "AMD GPU SDMA test failed at line $?"; exit 1; }
echo "AMD GPU SDMA ring, job and firmware tests passed"

${CC:-clang} -std=gnu99 -O1 -g -ffreestanding -fno-builtin \
    -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$amd" -D__MYOS_KERNEL__ -Ikernel/include -Ikernel/include/shared \
    test/amd-gpu-activation-test.c "$amd/vmhub/gart_active.c" "$amd/vmhub/gfxhub_v1.c" \
    "$amd/vmhub/mmhub_v1.c" "$amd/core/lifecycle.c" "$amd/psp/psp_v12.c" \
    "$amd/psp/ring_hw.c" "$amd/psp/psp_protocol.c" -o "$tmp/amd-activation"
"$tmp/amd-activation" || { echo "AMD GPU activation test failed at line $?"; exit 1; }
echo "AMD GPU GART/PSP activation tests passed"

${CC:-clang} -std=gnu99 -O1 -g -ffreestanding -fno-builtin \
    -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$amd" -D__MYOS_KERNEL__ -Ikernel/include -Ikernel/include/shared \
    test/amd-gpu-psp-submit-test.c "$amd/psp/submit.c" "$amd/tmr/tmr.c" "$amd/memory/vram.c" \
    "$amd/psp/psp_protocol.c" "$amd/memory/range.c" "$amd/core/lifecycle.c" -o "$tmp/amd-psp-submit"
"$tmp/amd-psp-submit" || { echo "AMD GPU PSP submit test failed at line $?"; exit 1; }
echo "AMD GPU PSP command, fence and TMR tests passed"

${CC:-clang} -std=gnu99 -O1 -g -ffreestanding -fno-builtin \
    -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$amd" -D__MYOS_KERNEL__ -Ikernel/include -Ikernel/include/shared \
    test/amd-gpu-vram-test.c "$amd/memory/vram.c" "$amd/memory/range.c" \
    "$amd/bios/atom.c" "$amd/bios/vram_usage.c" -o "$tmp/amd-vram"
"$tmp/amd-vram" || { echo "AMD GPU VRAM test failed at line $?"; exit 1; }
echo "AMD GPU VRAM reservation tests passed"

${CC:-clang} -std=gnu99 -O1 -g -ffreestanding -fno-builtin \
    -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -I"$amd" -D__MYOS_KERNEL__ -Ikernel/include -Ikernel/include/shared \
    test/amd-gpu-sdma-run-test.c "$amd/sdma/run.c" "$amd/sdma/test_job.c" \
    "$amd/core/lifecycle.c" -o "$tmp/amd-sdma-run"
"$tmp/amd-sdma-run" || { echo "AMD GPU SDMA execution test failed at line $?"; exit 1; }
echo "AMD GPU mock SDMA execution tests passed"

${CC:-clang} -std=gnu99 -O1 -g -ffreestanding -fno-builtin \
    -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -I"$amd" -D__MYOS_KERNEL__ -Ikernel/include -Ikernel/include/shared \
    test/amd-gpu-sdma-queue-test.c "$amd/sdma/queue.c" "$amd/sdma/ring.c" "$amd/sdma/packets.c" \
    "$amd/sdma/ring_config.c" "$amd/core/lifecycle.c" -o "$tmp/amd-sdma-queue"
"$tmp/amd-sdma-queue" || { echo "AMD GPU copy queue test failed at line $?"; exit 1; }
echo "AMD GPU mock copy queue tests passed"

${CC:-clang} -std=gnu99 -O1 -g -ffreestanding -fno-builtin \
    -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$amd" -D__MYOS_KERNEL__ -Ikernel/include -Ikernel/include/shared \
    test/amd-gpu-smu-test.c "$amd/hdp/hdp_v4.c" "$amd/smu/smu_v12.c" -o "$tmp/amd-smu"
"$tmp/amd-smu" || { echo "AMD GPU HDP/SMU test failed at line $?"; exit 1; }
echo "AMD GPU HDP/SMU tests passed"

${CC:-clang} -std=gnu99 -O1 -g -ffreestanding -fno-builtin \
    -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$amd" -D__MYOS_KERNEL__ -Ikernel/include -Ikernel/include/shared \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    test/amd-gpu-gfx-test.c "$amd/gfx/triangle.c" "$amd/memory/gpuvm.c" "$amd/memory/gpu_vm.c" \
    "$amd/memory/bo.c" "$amd/memory/range.c" "$amd/memory/gart.c" \
    "$amd/gfx/pm4.c" "$amd/gfx/test_job.c" "$amd/psp/psp_queue.c" \
    "$amd/psp/psp_protocol.c" "$amd/core/lifecycle.c" -o "$tmp/amd-gfx"
"$tmp/amd-gfx" || { echo "AMD GPU GFX/GPUVM test failed at line $?"; exit 1; }
echo "AMD GPU GFX/GPUVM tests passed"

${CC:-clang} -std=gnu99 -O1 -g -ffreestanding -fno-builtin \
    -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -I"$amd" -D__MYOS_KERNEL__ -Ikernel/include -Ikernel/include/shared \
    test/amd-gpu-tmr-owner-test.c "$amd/tmr/ownership.c" "$amd/memory/vram.c" \
    "$amd/memory/vram_exclusions.c" "$amd/memory/range.c" "$amd/bios/atom.c" \
    "$amd/bios/firmware_info.c" kernel/arch/x86_64/boot/ubs.c -o "$tmp/amd-tmr-owner"
"$tmp/amd-tmr-owner" || { echo "AMD GPU TMR ownership test failed at line $?"; exit 1; }
echo "AMD GPU TMR ownership and boot grant tests passed"


${CC:-clang} -std=gnu99 -O1 -g -ffreestanding -fno-builtin \
    -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -I"$amd" -D__MYOS_KERNEL__ -Ikernel/include -Ikernel/include/shared \
    test/amd-gpu-graphics-ring-test.c "$amd/gfx/graphics_ring.c" "$amd/core/lifecycle.c" -o "$tmp/amd-graphics-ring"
"$tmp/amd-graphics-ring" || { echo "AMD GPU graphics ring test failed at line $?"; exit 1; }
echo "AMD GPU mock graphics ring activation and fence tests passed"

${CC:-clang} -std=gnu99 -O1 -g -ffreestanding -fno-builtin \
    -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -I"$amd" -D__MYOS_KERNEL__ -Ikernel/include -Ikernel/include/shared \
    test/amd-gpu-mec-test.c "$amd/gfx/mec.c" "$amd/gfx/mqd.c" "$amd/gfx/pm4.c" "$amd/gfx/compute.c" \
    "$amd/memory/gpuvm.c" "$amd/core/lifecycle.c" -o "$tmp/amd-mec"
"$tmp/amd-mec" || { echo "AMD GPU compute queue test failed at line $?"; exit 1; }
echo "AMD GPU mock compute queue tests passed"

${CC:-clang} -std=gnu99 -O1 -g -ffreestanding -fno-builtin \
    -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$amd" -D__MYOS_KERNEL__ -Ikernel/include -Ikernel/include/shared \
    test/amd-gpu-dma-domain-test.c "$amd/memory/dma_domain.c" -o "$tmp/amd-dma-domain"
"$tmp/amd-dma-domain" || { echo "AMD GPU DMA domain test failed at line $?"; exit 1; }
echo "AMD GPU DMA domain policy tests passed"
