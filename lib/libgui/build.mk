LIBGUI_C := lib/libgui/gui.c lib/libgui/gui_draw.c lib/libgui/gui_font.c lib/libgui/gui_text.c lib/libgui/gui_pixels.c lib/libgui/gui_terminal.c lib/libgui/gui_regions.c lib/libgui/gui_redraw.c lib/libgui/gui_widget.c lib/libgui/gui_renderer.c lib/libgui/gui_renderer_software.c lib/libgui/gui_controls.c lib/libgui/gui_choice.c lib/libgui/gui_stepper.c lib/libgui/gui_combo.c lib/libgui/gui_tree_view.c lib/libgui/gui_layout.c lib/libgui/gui_flex_grid.c lib/libgui/gui_theme.c lib/libgui/gui_event_route.c lib/libgui/gui_accordion.c lib/libgui/gui_rich_text.c lib/libgui/gui_tooltip.c lib/libgui/gui_color_picker.c lib/libgui/gui_animation.c lib/libgui/gui_timing.c lib/libgui/gui_table.c lib/libgui/gui_model.c lib/libgui/gui_selection.c lib/libgui/gui_icons.c lib/libgui/gui_symbols.c lib/libgui/gui_edit.c lib/libgui/gui_drag.c lib/libgui/gui_text_field.c lib/libgui/gui_text_area.c lib/libgui/gui_menu.c lib/libgui/gui_menubar.c lib/libgui/gui_action.c lib/libgui/gui_app.c lib/libgui/gui_file_dialog.c lib/libgui/gui_prompt.c lib/libgui/gui_files.c lib/libgui/gui_components.c lib/libgui/gui_command_bar.c lib/libgui/gui_icon_resource.c lib/libgui/gui_status_bar.c lib/libgui/gui_file_view.c
$(eval $(call musl_shlib,gui,$(LIBGUI_C),freetype.so.6 fontclient vtscreen input clipboard sys myos image $(if $(CXX_FOUND),harfbuzz.so.0)))
# FreeType's headers come from the sysroot
$(MUSL_OBJ)/lib/libgui/gui_font.o: private MUSL_CFLAGS += -I$(FREETYPE_SYSROOT)/include/freetype2
$(MUSL_OBJ)/lib/libgui/gui_font.o: $(FREETYPE_STAMP)
ifneq ($(CXX_FOUND),)
$(MUSL_OBJ)/lib/libgui/gui_font.o: private MUSL_CFLAGS += -DMYOS_HAVE_HARFBUZZ=1
$(MUSL_OBJ)/lib/libgui/gui_font.o: $(call port_stamp,harfbuzz)
endif
