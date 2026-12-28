#!/usr/bin/env bash
# Host-side regression checks, independent of the OS image and QEMU.
set -euo pipefail
cd "$(dirname "$0")/.."
font=${1:-/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf}
tmp=$(mktemp -d)
trap 'rm -f "$tmp/incremental" "$tmp/damage" "$tmp/modules.h"; rmdir "$tmp"' EXIT
# FreeType of the build, with only the parts that a TrueType font needs
freetype=$(sh tools/fetch.sh sources freetype)
cat > "$tmp/modules.h" <<'END'
FT_USE_MODULE(FT_Module_Class, autofit_module_class)
FT_USE_MODULE(FT_Driver_ClassRec, tt_driver_class)
FT_USE_MODULE(FT_Module_Class, psnames_module_class)
FT_USE_MODULE(FT_Module_Class, sfnt_module_class)
FT_USE_MODULE(FT_Renderer_Class, ft_smooth_renderer_class)
END
includes=(-Ilib/libmyos/compat)
for dir in lib/*/include; do includes+=("-I$dir"); done
includes+=(-idirafter kernel/include/shared)     # like MUSL_CFLAGS: the C library's headers first
compile() {
    "${CC:-clang}" -std=gnu99 -O1 -g -fno-builtin -ffunction-sections -fdata-sections \
        -Wl,--gc-sections -no-pie -fsanitize=address,undefined -fno-sanitize-recover=all \
        "${includes[@]}" "$@"
}
compile test/gui-incremental-test.c lib/libvtscreen/vtscreen.c lib/libinput/keymap.c \
    lib/libgui/gui_{draw,regions,font,terminal,widget,controls,choice,stepper,combo,menubar,action,app,model,selection,table,tree_view,layout,flex_grid,theme,event_route,accordion,rich_text,tooltip,color_picker,animation,edit,drag,text_field,redraw,renderer}.c \
    -I"$freetype/include" -DFT2_BUILD_LIBRARY -DFT_CONFIG_MODULES_H="<$tmp/modules.h>" \
    -DTT_CONFIG_OPTION_GPOS_KERNING \
    "$freetype"/src/base/ft{base,bitmap,debug,init,mm,system}.c \
    "$freetype"/src/{autofit/autofit,gzip/ftgzip,lzw/ftlzw,psnames/psnames,sfnt/sfnt,smooth/smooth,truetype/truetype}.c \
    -o "$tmp/incremental"
"$tmp/incremental" < "$font"
compile test/gui-damage-test.c system/services/compositor/{damage,policy,render,scene,window}.c \
    lib/libgui/gui_{draw,regions,pixels}.c -o "$tmp/damage"
"$tmp/damage"
echo "Incremental GUI tests passed"
