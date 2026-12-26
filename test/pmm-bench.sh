#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
git archive "${BASE:-a51f4aa}" kernel | tar -xC "$tmp"
for k in "$tmp/kernel" kernel; do
    echo "$k"
    set -- -O2 -ffreestanding -fno-pie -no-pie -I"$k/include" -I"$k/include/shared" -I"$k/mm" test/pmm-bench.c
    if [ -f "$k/mm/frame_map.c" ]; then set -- "$@" "$k/mm/frame_map.c"; fi
    ${CC:-clang} "$@" -o "$tmp/native"
    if [ -n "${CACHE_SIM:-}" ]; then
        ${CC:-clang} "$@" -DCACHE_SIM -static -o "$tmp/sim"
    fi
    for prefix in 8 256 2048; do
        for run in 0 1; do
            "$tmp/native" "$prefix" "$run"
            if [ -n "${CACHE_SIM:-}" ]; then
                valgrind --tool=cachegrind --cache-sim=yes --instr-at-start=no \
                    --I1=32768,8,64 --D1=49152,12,64 --LL=33554432,16,64 \
                    --cachegrind-out-file="$tmp/cg" --log-file="$tmp/log" "$tmp/sim" "$prefix" "$run"
                awk '/^summary:/ {print "instructions", $2, "D1 misses", $6+$9, "LLd misses", $7+$10}' "$tmp/cg"
            fi
        done
    done
done
