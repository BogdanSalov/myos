# Project entry points. Component build rules live beside their sources.
.DEFAULT_GOAL := all
.PHONY: all build image run qemu qemu-debug kernel apps config-check configure clean usb usb-init disk disk-init disk-space disk-remove boot-install boot-remove tap-nat ffmpeg browser-deps clang test

all: image

qemu: run

# tools/progress.sh shows the parts, a bar and the time left; make V=1 the commands
BUILD_MAKE = $(MAKE) --no-print-directory -f tools/build.mk
PROGRESS = $(if $(filter 1,$(V)),,bash tools/progress.sh)

build image kernel apps browser-deps clang:
	+@$(PROGRESS) $(BUILD_MAKE) $@

# What these do after the build needs the terminal: QEMU, questions, passwords
run qemu-debug: BUILD_FIRST := image
usb usb-init disk disk-init: BUILD_FIRST := disk-files
boot-install: BUILD_FIRST := loader
ffmpeg: BUILD_FIRST := ffmpeg-needs
run qemu-debug usb usb-init disk disk-init boot-install ffmpeg:
	+@$(PROGRESS) $(BUILD_MAKE) $(BUILD_FIRST)
	+@$(BUILD_MAKE) $@

# Which tests: make test T="systest net", T=all (test/run.py says more)
T ?= systest
CPUS ?= 2
test:
	+@$(PROGRESS) $(BUILD_MAKE) image
	@python3 test/run.py --cpus $(CPUS) $(if $(JOBS),--jobs $(JOBS)) $(T)

config-check tap-nat boot-remove disk-space disk-remove:
	+@$(BUILD_MAKE) $@

configure:
	sh tools/configure.sh $(CONFIGURE_ARGS)

clean:
	rm -rf build
