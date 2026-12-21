#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
${CC:-cc} -O2 -g -ffreestanding -Wall -Wextra -Werror -no-pie \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Ikernel/include -Ikernel/include/shared -Ikernel/mm test/mm-test.c \
    kernel/mm/frame_map.c kernel/mm/page_index.c kernel/mm/vma_index.c \
    kernel/mm/object_cache.c -o "$tmp/mm"
ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=0} "$tmp/mm"
