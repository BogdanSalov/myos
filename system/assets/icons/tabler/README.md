# Tabler Icons for MyOS

Unmodified outline SVG sources (and the filled circle) from
https://github.com/tabler/tabler-icons/tree/v3.34.1/icons
under MIT (see LICENSE). Names match upstream except circle-filled.

The disk/USB staging script renders 48x48 transparent PNGs to
/assets/icons/tabler using rsvg-convert or Python CairoSVG on the host.
MyOS uses its existing libimage/libpng decoder, not an SVG parser.
Install librsvg2-bin or python3-cairosvg on Debian/Ubuntu hosts.

Use gui_icon_draw_named(renderer, "folder", rect, color), 
gui_button_set_icon(button, "save-name"), or gui_command_item_t.icon_name.
For arbitrary colored PNG resources use gui_icon_resource_load and
gui_icon_resource_draw. The actual save icon is named device-floppy.

To add a new icon copy an upstream SVG and preserve its license.
The PNG is regenerated automatically on staging. No C geometry is needed.
