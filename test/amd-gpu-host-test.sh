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
