#!/bin/sh
# The parts of the MT7921 driver that need no card, on this machine: WPA2 (keys, frames,
# the handshake), the DMA rings, scanning and the frames it sends (test/mt7921e-*-test.c).
# What a test neither calls nor replaces isn't linked: a call of it would crash the test.
# A test ends with 0, or with the line of the check that failed
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
# run name [files]: kernel/drivers/net/mt7921e_<file>.c, or kernel/lib/<file>.c for lib/<file>
run() {
    name=$1
    shift
    sources=
    for file; do
        case $file in
        lib/*) sources="$sources kernel/$file.c" ;;
        *) sources="$sources kernel/drivers/net/mt7921e_$file.c" ;;
        esac
    done
    ${CC:-clang} -std=gnu99 -O1 -g -ffreestanding -fno-builtin -Wall -Wextra -Werror -no-pie \
        -Wl,--unresolved-symbols=ignore-all \
        -fsanitize=address,undefined -fno-sanitize-recover=all \
        -D__MYOS_KERNEL__ -Ikernel/include -Ikernel/include/shared \
        "test/mt7921e-$name-test.c" $sources -o "$tmp/$name"
    "$tmp/$name" || { echo "MT7921 $name: FAILED ($?)"; exit 1; }
    echo "MT7921 $name: passed"
}
run sae sae lib/p256 lib/sha256 lib/aes
run wpa2 lib/aes lib/sha256 crypto ccmp ccmp_frame wpa2 link tx assoc mcu_sta resources net \
    rsn phy regdom ba
run dma
run scan assoc dma scan mcu_sta regdom rsn phy
run tx tx
