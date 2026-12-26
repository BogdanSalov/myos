# Project entry points. Component build rules live beside their sources.
.DEFAULT_GOAL := all
.PHONY: all build image run qemu qemu-debug kernel apps config-check configure clean usb usb-init tap-nat ffmpeg

all: image

qemu: run

build image run qemu-debug kernel apps config-check usb usb-init tap-nat ffmpeg:
	+$(MAKE) -f tools/build.mk $@

configure:
	sh tools/configure.sh $(CONFIGURE_ARGS)

clean:
	rm -rf build
