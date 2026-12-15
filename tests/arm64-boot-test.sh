#!/bin/sh
# Boot the AArch64 ELF and verify exception + GICv3 SGI round trips.
set -eu
log="${TMPDIR:-/tmp}/myos-arm64-boot.log"
set +e
timeout 8s make ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- qemu >"$log" 2>&1
status=$?
set -e
if [ "$status" -ne 124 ] && [ "$status" -ne 137 ]; then
    cat "$log"
    echo "ARM64 QEMU exited unexpectedly (status=$status)" >&2
    exit 1
fi
for expected in \
    "MyOS ARM64: running at EL1" \
    "MyOS ARM64: VBAR_EL1 exception vectors installed" \
    "MyOS ARM64: SVC exception handled, returning" \
    "MyOS ARM64: exception return path verified" \
    "MyOS ARM64: GICv3 distributor and CPU interface ready" \
    "MyOS ARM64: GICv3 SGI IRQ handled and acknowledged" \\
    "MyOS ARM64: Generic Timer armed at 100 Hz" \\
    "MyOS ARM64: Generic Timer IRQ verified"
do
    if ! grep -Fq "$expected" "$log"; then
        cat "$log"
        echo "ARM64 GICv3 smoke test missing: $expected" >&2
        exit 1
    fi
done
cat "$log"
echo "ARM64 QEMU boot + GICv3 smoke test passed."
