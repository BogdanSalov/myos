#!/bin/sh
# Populate a new system only. An existing USB installation or a custom
# ASSETS_DIR may already supply the user's preferred fonts.
set -eu
dest=$1
for root in "$@"; do
    for dir in "$root/config/fontd" "$root/assets/fonts"; do
        if [ -d "$dir" ] && [ -n "$(find "$dir" -type f \( -iname '*.ttf' -o -iname '*.otf' \) -print -quit)" ]; then
            exit 0
        fi
    done
done

for dir in /usr/share/fonts/truetype/dejavu /usr/share/fonts/dejavu-sans-fonts /usr/share/fonts/dejavu; do
    [ -f "$dir/DejaVuSans.ttf" ] || continue
    for license in /usr/share/doc/fonts-dejavu-core/copyright /usr/share/licenses/dejavu*/LICENSE* "$dir/LICENSE"; do
        [ -f "$license" ] || continue
        mkdir -p "$dest/assets/fonts"
        cp "$license" "$dest/assets/fonts/DejaVu-LICENSE.txt"
        cp "$dir/DejaVuSans.ttf" "$dest/assets/fonts/"
        # Web pages use bold letters and ones with serifs too
        for more in Sans-Bold Serif Serif-Bold SansMono-Bold; do
            for other in "$dir" /usr/share/fonts/dejavu-serif-fonts /usr/share/fonts/dejavu-sans-mono-fonts; do
                [ ! -f "$other/DejaVu$more.ttf" ] || cp "$other/DejaVu$more.ttf" "$dest/assets/fonts/"
            done
        done
        for mono in "$dir" /usr/share/fonts/dejavu-sans-mono-fonts; do
            if [ -f "$mono/DejaVuSansMono.ttf" ]; then
                cp "$mono/DejaVuSansMono.ttf" "$dest/assets/fonts/"
                break
            fi
        done
        exit 0
    done
done
echo "No fonts found. Install DejaVu or provide .ttf or .otf files in ASSETS_DIR/fonts for graphical text." >&2
