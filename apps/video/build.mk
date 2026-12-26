# The video player is built only when FFmpeg is there (`make ffmpeg`,
# lib/ffmpeg/build.mk): its libraries and headers are in the musl sysroot then
ifneq ($(wildcard $(FFMPEG_CURRENT)),)
PROGRAMS += apps/video/video

VIDEO_O := $(patsubst %.c,$(MUSL_OBJ)/%.o,$(wildcard apps/video/*.c))
$(VIDEO_O): $(FFMPEG_STAMP)
$(BIN)/apps/video/video: $(VIDEO_O) \
	$(ULIB)/libgui.so $(ULIB)/libmyos.so $(ULIB)/libinput.so $(ULIB)/libsys.so $(ULIB)/libaudio.so
# The stack size is for the threads that the decoders make (musl's own is 128 KB)
$(BIN)/apps/video/video: private MUSL_LDFLAGS := -Wl,-z,stack-size=1048576
$(BIN)/apps/video/video: private so_files += -lavformat -lavcodec -lswscale -lswresample -lavutil
endif
