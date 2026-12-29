#!/bin/sh
# Rasterize vendored SVG resources on the build host, never in MyOS.
set -eu
dest=${1:?usage: stage-icons.sh destination}
src=system/assets/icons/tabler
mkdir -p "$dest"
if command -v rsvg-convert >/dev/null 2>&1; then
    raster() { rsvg-convert -w 48 -h 48 -o "$2" "$1"; }
elif command -v python3 >/dev/null 2>&1 && python3 -c 'import cairosvg' >/dev/null 2>&1; then
    raster() { python3 -m cairosvg -W 48 -H 48 -o "$2" "$1"; }
else
    echo "Icon staging requires rsvg-convert (librsvg2-bin) or Python CairoSVG." >&2
    exit 1
fi
for svg in "$src"/svg/*.svg; do
    name=${svg##*/}; name=${name%.svg}
    raster "$svg" "$dest/$name.png"
done
cp "$src/LICENSE" "$dest/LICENSE"
