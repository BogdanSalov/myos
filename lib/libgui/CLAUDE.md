# libgui

Client of the compositor and the widgets. The headers in `include/` describe every module; the protocol is at the top of `gui.h`. Tests: `make test T="gui host-gui desktop"`.

- `gui.c`: connection, windows, events. `gui_wait_sources` waits for native handles, queued GUI events and internal service notifications together. Window/drag surfaces are transferred read-only; screen capture is writable. Two buffers per window: draw, `gui_damage`, and after `GUI_FRAME` libgui swaps them itself, so `canvas.pixels` may change after `gui_event`.
- `gui_widget.c`: the tree. `gui_widget_place` ties each edge to the parent (`GUI_START/CENTER/END`): no layout code on resize, only `gui_widgets_layout` after `gui_resize`. Focus, Tab, capture and context menus (`context_menu` hook, looked for up to `tree.root`) are here.
- Widgets: `gui_controls.c` (button, label, list, check box, panel, meter, slider, tabs, image), `gui_choice.c` (switch, segmented choice), `gui_stepper.c` (integer stepper), `gui_combo.c`, `gui_tree_view.c`, `gui_table.c`, `gui_text_field.c`, `gui_text_area.c`, `gui_icons.c` (icons on a grid), `gui_symbols.c` (legacy symbol mapping, tool button), `gui_icon_resource.c` (named PNG assets and color masks).
- `gui_edit.c`: selection, clipboard and the Cut/Copy/Paste menu of everything with text. Programs need no code for it.
- `gui_drag.c`: drag and drop over the protocol (the part in `gui.c`). Widgets with text need no code; a program sets the `drag` hook of a widget, `gui_drag_open` for a window that opens files. A new kind of data is only a new name.
- `gui_menu.c`, `gui_menubar.c`, `gui_file_dialog.c`, `gui_prompt.c`: one of each open per process. Order in a program's loop: `gui_file_dialog_event` / `gui_prompt_event` first, then `gui_menubar_event`, then the widgets. A menu bar runs the shortcuts written in its items.
- For new programs, `gui_menubar_attach` places a menu bar under the window title and routes its input through the widget tree; `gui_file_dialog_open_auto` and `gui_open_file/gui_save_file/gui_select_folder` dispatch via gui_event. Manual APIs remain supported.
- Text: only `gui_font.c` knows FreeType; everything else draws through `gui_font.h` / `gui_text.h`. A text box is 16 px per scale unit tall (12 px em + descenders): lower ones cut letters.
- Drawing: `gui_renderer*.c`, `gui_draw.c`, `gui_pixels.c`; what to redraw: `gui_redraw.c`, `gui_regions.c`.

- Opt-in themes and per-widget overrides: `gui_theme.h`. Capture/target/bubble input hooks: `gui_event_route.h`; detach removes bindings and listeners.
- Extra widgets: `gui_rich_text.h` (styled spans), `gui_tooltip.h` (delayed overlay), `gui_color_picker.h` (RGB selection).
- `gui_timing.h`: native monotonic time and one-shot timer deadlines for animations/tooltips; no polling thread. File dialogs subscribe to kernel mount and directory changes while open.
- Containers: `gui_layout.h` (automatic boxes, weighted flex, grid, accordion, split panes, scrolling content); `gui_animation.h` (caller-driven scalar animation). Rebuild GUI clients when public widget/renderer structs change.

- `gui_action.h`: borrowed command catalogue, shared shortcut parser and dynamic command flags. `gui_menu_open_state` replaces duplicated context-menu state preparation in applications.

- `gui_model.h`, `gui_selection.h`: non-owning row model with reset/range notifications, stable-ID single/multiple selection, optional binding to `gui_table_t`. Music Player uses this binding for its playlist.

- `gui_app.h`: non-owning application loop for registered widget windows, frame-driven repaint, optional resize/layout dispatch and native wait items. Text Editor and PNG Viewer use it.

- Applications use the shared switch (Settings), combo (file chooser), flex layout (File Manager toolbar) and split views (Process Monitor), rather than hand-built equivalents.

- Named icons: `gui_icon_resource.h`, `gui_button_set_icon`, `gui_command_item_t.icon_name`, `gui_icon_set_name`. Tabler sources and license are under `system/assets/icons/tabler`; `tools/stage-icons.sh` prepares the disk resources (host rsvg-convert or CairoSVG). Do not implement icon geometry in widgets.
