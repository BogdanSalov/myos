# FFmpeg: libavcodec, libavformat, libavfilter, libswscale, libswresample, libavutil in
# /system/libs, ffmpeg and ffprobe in /system/bin. Its sources are not in this
# repository and a plain `make` never downloads them: `make ffmpeg` gets the release of
# third_party/sources.cfg and builds it into external/ffmpeg (tools/ffmpeg.sh), or finds
# that it is there already. After that every image and USB drive has it.
#   make ffmpeg                    the formats files really have (tools/ffmpeg.sh)
#   make ffmpeg FFMPEG_SET=full    everything FFmpeg has
# LGPL 2.1+: programs use the shared libraries, `$(MUSL_CC) ... -lavcodec`
FFMPEG_SET ?= play
FFMPEG_DIR := external/ffmpeg
FFMPEG_CURRENT := $(FFMPEG_DIR)/current
FFMPEG_STAMP := $(BUILD)/musl/ffmpeg-installed
FFMPEG_ENV = env -u MAKEFLAGS -u MFLAGS -u MAKELEVEL -u MAKEOVERRIDES \
	FFMPEG_SET="$(FFMPEG_SET)" FFMPEG_DIR="$(FFMPEG_DIR)" FFMPEG_WORK="$(BUILD)/ffmpeg" \
	MUSL_SYSROOT="$(MUSL_SYSROOT)" MUSL_CC="$(MUSL_CC)" MUSL_LIBDIR="$(MUSL_LIBDIR)" \
	CC="$(CC)" AR="$(AR)" NM="$(NM)" READELF="$(ARCH_READELF)" OPT_CFLAGS="$(OPT_CFLAGS)"

.PHONY: ffmpeg ffmpeg-needs
ffmpeg-needs: $(MUSL_CC) $(ZLIB_STAMP)
ffmpeg: ffmpeg-needs
	@$(FFMPEG_ENV) sh tools/ffmpeg.sh build
	@echo "== The next make, make run or make usb puts it on the disk"

ifneq ($(wildcard $(FFMPEG_CURRENT)),)
ROOTFS_FILES += $(FFMPEG_STAMP)
# For tools/stage-root.sh
export FFMPEG_DISK := $(FFMPEG_DIR)/$(shell cat $(FFMPEG_CURRENT))/disk
endif

# After MUSL_STAMP: a rebuild of musl makes the sysroot anew
$(FFMPEG_STAMP): $(FFMPEG_CURRENT) $(MUSL_STAMP)
	$(FFMPEG_ENV) sh tools/ffmpeg.sh sysroot
	touch $@
