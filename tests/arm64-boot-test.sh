#!/bin/sh
# Boot the AArch64 ELF on QEMU virt and require the EL1 UART banner.
set -eu

log="${TMPDIR:-/tmp}/myos-arm64-boot.log"
set +e
timeout 8s make ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- qemu >"$log" 2>&1
status=$?
set -e

# A successful kernel deliberately waits forever; timeout is therefore expected.
if [ "$status" -ne 124 ] && [ "$status" -ne 137 ]; then
    cat "$log"
    echo "ARM64 QEMU exited unexpectedly (status=$status)" >&2
    exit 1
fi

if ! grep -Fq "MyOS ARM64: running at EL1" "$log"; then
    cat "$log"
    echo "ARM64 kernel did not reach the EL1 UART banner" >&2
    exit 1
fi

cat "$log"
echo "ARM64 QEMU boot smoke test passed."
