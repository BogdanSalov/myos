#!/bin/sh
# Boot the real seatd + compositor + GUI client stack and verify protocol progress.
set -u
IMG=${1:-build/test-gui.img}
MODE=${2:-optimized}
LOG=build/test-gui-${MODE}.log
QEMU=${QEMU:-qemu-system-x86_64}
CODE=$(ls /usr/share/edk2/ovmf/OVMF_CODE.fd /usr/share/OVMF/OVMF_CODE_4M.fd /usr/share/OVMF/OVMF_CODE.fd 2>/dev/null | head -n 1)
VARS=$(ls /usr/share/edk2/ovmf/OVMF_VARS.fd /usr/share/OVMF/OVMF_VARS_4M.fd /usr/share/OVMF/OVMF_VARS.fd 2>/dev/null | head -n 1)
if [ -z "$CODE" ] || [ -z "$VARS" ]; then
    echo "UEFI firmware (OVMF) not found"
    exit 1
fi
cp "$VARS" "build/test-gui-${MODE}-vars.fd"
RUN="build/test-gui-${MODE}-run.img"
cp "$IMG" "$RUN"
timeout ${TEST_TIMEOUT:-45} "$QEMU" -machine q35 -device intel-iommu,aw-bits=48,caching-mode=on -m 512 -smp 2 -display none -vga std -no-reboot \
    -drive if=pflash,format=raw,readonly=on,file="$CODE" \
    -drive if=pflash,format=raw,file="build/test-gui-${MODE}-vars.fd" \
    -drive file="$RUN",format=raw,if=none,id=disk -device nvme,drive=disk,serial=TEST -serial "file:$LOG"
STATUS=$?
if [ "$STATUS" -eq 124 ]; then
    echo "GUI test: QEMU timed out (see $LOG)"
fi
grep -E "GUI-E2E:|compositor:|seatd:|PANIC|BUG:|init: power off" "$LOG" | tail -n 30 || true
if grep -q "GUI-E2E: PASS:" "$LOG" &&
   grep -q "GUI-E2E: BENCH windows=12 rounds=12 updates=144 moves=144 resizes=3" "$LOG" &&
   grep -q "compositor: renderer=${MODE} " "$LOG" &&
   grep -q "init: power off" "$LOG" &&
   ! grep -q "GUI-E2E: FAIL:" "$LOG" &&
   ! grep -q "PANIC\|BUG:" "$LOG"; then
    if [ "$MODE" = optimized ]; then
        grep -q "compositor: framebuffer warmup renderer=optimized" "$LOG" || exit 1
    else
        grep -q "compositor: framebuffer warmup skipped renderer=baseline" "$LOG" || exit 1
    fi
    echo "GUI end-to-end test ($MODE): passed"
    exit 0
fi
echo "GUI end-to-end test: FAILED (see $LOG)"
exit 1
