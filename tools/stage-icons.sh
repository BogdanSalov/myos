#!/bin/sh
# Rasterize vendored SVG resources on the build host, never in MyOS.
set -eu
dest=${1:?usage: stage-icons.sh destination}
src=system/assets/icons/tabler
mkdir -p "$dest"
if command -v rsvg-convert >/dev/null 2>&1; then
    for svg in "$src"/svg/*.svg; do
        name=${svg##*/}; name=${name%.svg}
        rsvg-convert -w 48 -h 48 -o "$dest/$name.png" "$svg"
    done
elif command -v python3 >/dev/null 2>&1 && python3 -c 'import cairosvg' >/dev/null 2>&1; then
    python3 - "$src/svg" "$dest" <<'PYTHON'
from pathlib import Path
import sys
import cairosvg
src, dest = map(Path, sys.argv[1:])
for svg in sorted(src.glob("*.svg")):
    cairosvg.svg2png(url=str(svg), write_to=str(dest / (svg.stem + ".png")),
                    output_width=48, output_height=48)
PYTHON
else
    cat >&2 <<'HELP'
Icon staging requires the host executable rsvg-convert or Python CairoSVG.
Install the converter for your distribution:
  Fedora:        sudo dnf install librsvg2-tools
  Debian/Ubuntu: sudo apt install librsvg2-bin
  Arch Linux:    sudo pacman -S librsvg
The librsvg2 library alone is not enough on Fedora.
Verify with: rsvg-convert --version
Then retry make.
HELP
    exit 1
fi
cp "$src/LICENSE" "$dest/LICENSE"
