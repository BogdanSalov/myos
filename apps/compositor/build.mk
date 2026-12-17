PROGRAMS += compositor

$(BIN)/compositor: $(BUILD)/user/apps/compositor/compositor.o \
	$(BUILD)/user/apps/compositor/compositor_client.o \
	$(BUILD)/user/apps/compositor/compositor_window.o \
	$(BUILD)/user/apps/compositor/compositor_profile.o \
	$(BUILD)/user/apps/compositor/compositor_scene.o \
	$(BUILD)/user/apps/compositor/compositor_damage.o \
	$(BUILD)/user/apps/compositor/compositor_render.o
