#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
printf '#include <stdint.h>\n#include <stddef.h>\n' > "$tmp/types.h"
for mode in regular profile; do
    set --
    if [ "$mode" = profile ]; then
        set -- -DHEAP_DEBUG -DHEAP_PROFILE
    fi
    ${CC:-clang} "$@" -std=gnu11 -O2 -g -pthread -Wall -Wextra -Werror \
        -fsanitize=address,undefined -fno-sanitize-recover=all -no-pie \
        -I"$tmp" -Ikernel/include -Ikernel/mm test/heap-test.c \
        kernel/mm/heap.c kernel/mm/heap_blocks.c kernel/mm/kheap.c -o "$tmp/test"
    ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=0} "$tmp/test"
done
