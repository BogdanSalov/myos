#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
headers=$(sh tools/fetch.sh sources vulkan-headers)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
${CC:-cc} -std=gnu99 -Wall -Wextra -Werror -pthread -I"$headers/include" \
    lib/libvulkan/instance.c lib/libvulkan/device.c lib/libvulkan/memory.c \
    lib/libvulkan/command.c lib/libvulkan/dispatch.c lib/libvulkan/backend/*.c \
    test/vulkan-host-test.c -o "$tmp/test"
"$tmp/test"

${CC:-cc} -std=gnu99 -Wall -Wextra -Werror -pthread -I"$headers/include" \
    lib/libvulkan/instance.c lib/libvulkan/device.c lib/libvulkan/memory.c \
    lib/libvulkan/command.c lib/libvulkan/dispatch.c lib/libvulkan/backend/*.c \
    -Wl,--wrap=open,--wrap=close,--wrap=ioctl test/vulkan-amd-transport-test.c -o "$tmp/amd"
"$tmp/amd"
