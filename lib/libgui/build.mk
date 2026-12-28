LIBGUI_C := lib/libgui/gui.c lib/libgui/gui_draw.c lib/libgui/gui_font.c lib/libgui/gui_text.c lib/libgui/gui_pixels.c lib/libgui/gui_terminal.c lib/libgui/gui_regions.c lib/libgui/gui_redraw.c lib/libgui/gui_widget.c lib/libgui/gui_renderer.c lib/libgui/gui_renderer_software.c lib/libgui/gui_controls.c lib/libgui/gui_choice.c lib/libgui/gui_stepper.c lib/libgui/gui_table.c lib/libgui/gui_icons.c lib/libgui/gui_symbols.c lib/libgui/gui_edit.c lib/libgui/gui_drag.c lib/libgui/gui_text_field.c lib/libgui/gui_text_area.c lib/libgui/gui_menu.c lib/libgui/gui_menubar.c lib/libgui/gui_file_dialog.c lib/libgui/gui_prompt.c lib/libgui/gui_files.c
$(eval $(call musl_shlib,gui,$(LIBGUI_C),freetype.so.6 fontclient vtscreen input clipboard sys myos))
# FreeType's headers come from the sysroot
$(MUSL_OBJ)/lib/libgui/gui_font.o: private MUSL_CFLAGS += -I$(FREETYPE_SYSROOT)/include/freetype2
$(MUSL_OBJ)/lib/libgui/gui_font.o: $(FREETYPE_STAMP)
