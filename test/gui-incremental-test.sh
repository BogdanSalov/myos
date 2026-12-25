#!/usr/bin/env bash
# Host-side regression checks, independent of the OS image and QEMU.
set -euo pipefail
cd "$(dirname "$0")/.."
font=${1:-/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf}
tmp=$(mktemp -d)
trap 'rm -f "$tmp/incremental" "$tmp/damage"; rmdir "$tmp"' EXIT
includes=(-Ilib/libmyos/compat)
for dir in lib/*/include; do includes+=("-I$dir"); done
includes+=(-idirafter kernel/include/shared)     # like MUSL_CFLAGS: the C library's headers first
compile() {
    "${CC:-gcc}" -std=gnu99 -O1 -g -fno-builtin -ffunction-sections -fdata-sections \
        -Wl,--gc-sections -no-pie -fsanitize=address,undefined -fno-sanitize-recover=all \
        "${includes[@]}" "$@"
}
compile test/gui-incremental-test.c lib/libvtscreen/vtscreen.c lib/libinput/keymap.c \
    lib/libgui/gui_{draw,regions,font,terminal,widget,controls,edit,text_field,redraw,renderer}.c \
    lib/libfont/font_{ot,render}.c -o "$tmp/incremental"
"$tmp/incremental" < "$font"
compile test/gui-damage-test.c system/services/compositor/compositor_{damage,render,scene,window}.c \
    lib/libgui/gui_{draw,regions,pixels}.c -o "$tmp/damage"
"$tmp/damage"
echo "Incremental GUI tests passed"
