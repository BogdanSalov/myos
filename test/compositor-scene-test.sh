#!/usr/bin/env bash
# In-memory compositor regression, independent of QEMU and FreeType downloads.
set -euo pipefail
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
includes=(-Ilib/libmyos/compat)
for dir in lib/*/include; do includes+=("-I$dir"); done
includes+=(-idirafter kernel/include/shared)
"${CC:-clang}" -std=gnu99 -O1 -g -fno-builtin -ffunction-sections -fdata-sections \
    -Wl,--gc-sections -no-pie -fsanitize=address,undefined -fno-sanitize-recover=all \
    "${includes[@]}" test/gui-damage-test.c \
    system/services/compositor/{damage,decoration,policy,render,render_frontend,render_pipeline,render_graph,render_resource,request,resize,scene,scene_graph,scene_tree,scene_geometry,affine,animation,surface_sampling,surface_regions,viewport,window,snap,output,display_framebuffer,display_headless,buffer_budget,client_storage}.c \
    lib/libgui/gui_{draw,regions,pixels}.c -o "$tmp/scene"
"$tmp/scene"
"${CC:-clang}" -std=gnu99 -fno-builtin "${includes[@]}" -fsyntax-only lib/libgui/gui.c
# Also compile the production event loop and VMO/drag adapters: the pixel
# fixture stubs these paths and would otherwise miss interface regressions.
"${CC:-clang}" -std=gnu99 -fno-builtin "${includes[@]}" -fsyntax-only \
    system/services/compositor/{compositor,buffer,drag,input}.c
echo "Compositor scene regression tests passed"
