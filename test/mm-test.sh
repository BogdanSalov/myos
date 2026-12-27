#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
build() {
    out=$1
    shift
    ${CC:-clang} -O2 -g -ffreestanding -Wall -Wextra -Werror -no-pie \
        -fsanitize=address,undefined -fno-sanitize-recover=all \
        -D__MYOS_KERNEL__ -Ikernel/include -Ikernel/include/shared -Ikernel/mm "$@" -o "$tmp/$out"
}
build mm test/mm-test.c kernel/mm/frame_map.c kernel/mm/page_index.c \
    kernel/mm/vma_index.c kernel/mm/object_cache.c
build memobj test/memobj-test.c
export ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=0}
"$tmp/mm"
"$tmp/memobj"
