#!/bin/sh
# Boot init -> seatd -> compositor -> shell + ordinary GUI client.
set -u
IMG=${1:-build/test-desktop.img}
LOG=build/test-desktop.log
QEMU=${QEMU:-qemu-system-x86_64}
CODE=$(ls /usr/share/edk2/ovmf/OVMF_CODE.fd /usr/share/OVMF/OVMF_CODE_4M.fd /usr/share/OVMF/OVMF_CODE.fd 2>/dev/null | head -n 1)
VARS=$(ls /usr/share/edk2/ovmf/OVMF_VARS.fd /usr/share/OVMF/OVMF_VARS_4M.fd /usr/share/OVMF/OVMF_VARS.fd 2>/dev/null | head -n 1)
if [ -z "$CODE" ] || [ -z "$VARS" ]; then
    echo "UEFI firmware (OVMF) not found"
    exit 1
fi
cp "$VARS" build/test-desktop-vars.fd
RUN=build/test-desktop-run.img
cp "$IMG" "$RUN"
timeout ${TEST_TIMEOUT:-90} "$QEMU" -m 512 -smp 2 -display none -vga std -no-reboot \
    -drive if=pflash,format=raw,readonly=on,file="$CODE" \
    -drive if=pflash,format=raw,file=build/test-desktop-vars.fd \
    -drive file="$RUN",format=raw -serial "file:$LOG"
STATUS=$?
if [ "$STATUS" -eq 124 ]; then
    echo "Desktop integration test: QEMU timed out (see $LOG)"
fi
grep -E "DESKTOP-E2E:|compositor:|compositor shell:|seatd:|PANIC|BUG:|init: power off" "$LOG" | tail -n 80 || true
if grep -q "DESKTOP-E2E: PASS" "$LOG" &&
   grep -q "compositor: .* frames" "$LOG" &&
   grep -Eq "compositor: stats final (renderer=[a-z]+ )?frames=[1-9][0-9]* .*pixels=[1-9][0-9]* bytes=[1-9][0-9]*" "$LOG" &&
   grep -q "init: power off" "$LOG" &&
   ! grep -q "DESKTOP-E2E: FAIL" "$LOG" &&
   ! grep -q "PANIC\|BUG:" "$LOG"; then
    echo "Desktop integration test: passed"
    exit 0
fi
echo "Desktop integration test: FAILED (see $LOG)"
exit 1
