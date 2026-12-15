#!/bin/sh
# Boot the AArch64 ELF and verify a real SVC exception round trip.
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

for expected in \
    "MyOS ARM64: running at EL1" \
    "MyOS ARM64: VBAR_EL1 exception vectors installed" \
    "MyOS ARM64: SVC exception handled, returning" \
    "MyOS ARM64: exception return path verified"
do
    if ! grep -Fq "$expected" "$log"; then
        cat "$log"
        echo "ARM64 exception smoke test missing: $expected" >&2
        exit 1
    fi
done

cat "$log"
echo "ARM64 QEMU boot smoke test passed."
