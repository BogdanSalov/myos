# Tabler Icons for MyOS

Unmodified outline SVG sources (and the filled circle) from
https://github.com/tabler/tabler-icons/tree/v3.34.1/icons
under MIT (see LICENSE). Names match upstream except circle-filled.

The disk/USB staging script renders 48x48 transparent PNGs to
/assets/icons/tabler using rsvg-convert or Python CairoSVG on the host.
MyOS uses its existing libimage/libpng decoder, not an SVG parser.
Install the host converter once before building:
- Fedora: `sudo dnf install librsvg2-tools` (not just librsvg2).
- Debian/Ubuntu: `sudo apt install librsvg2-bin`.
- Arch Linux: `sudo pacman -S librsvg`.

Verify with `rsvg-convert --version`. Python CairoSVG is also supported.
No converter is needed inside MyOS.

Use gui_icon_draw_named(renderer, "folder", rect, color), 
gui_button_set_icon(button, "device-floppy"), or gui_command_item_t.icon_name.
For arbitrary colored PNG resources use gui_icon_resource_load and
gui_icon_resource_draw. 

To add a new icon copy an upstream SVG and preserve its license.
The PNG is regenerated automatically on staging. No C geometry is needed.
