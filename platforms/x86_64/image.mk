# x86-64 UEFI disk image and QEMU launch.
LOADER_DIR := kernel/arch/x86_64/boot/uefi
CARGO ?= cargo
EFI_LOADER := $(BUILD)/uefi/x86_64-unknown-uefi/release/BOOTX64.efi
LOADER_FILES := $(shell find $(LOADER_DIR)/src -type f) $(LOADER_DIR)/Cargo.toml $(LOADER_DIR)/Cargo.lock
export EFI_LOADER
# cargo runs its own jobs: the ones of make are not given to it. It links the macros of the
# loader's libraries for the build machine with cc, which is there only with gcc
CARGO_ENV = env -u MAKEFLAGS -u MFLAGS $(if $(filter 1,$(BUILD_COLOR)),CARGO_TERM_COLOR=always) \
	$(if $(shell command -v cc),,CARGO_TARGET_X86_64_UNKNOWN_LINUX_GNU_LINKER=$(CC))

IMAGE := $(BUILD)/myos.img
ASSETS_DIR ?= system/core/shell/assets
RESOURCE_FILES := system/core/shell/shell.cfg system/core/init/init.cfg lib/libinput/keyboard.cfg system/services/netd/dns.cfg system/services/netd/online.cfg lib/libtls/ca-certificates.pem $(wildcard apps/*/*.desktop system/drivers/*/*.drv) \
	$(shell find kernel/drivers/net/firmware -type f) $(wildcard kernel/drivers/video/amd/firmware/blobs/amdgpu/*.bin) \
	$(if $(ASSETS_DIR),$(shell find "$(ASSETS_DIR)" -type f 2>/dev/null)) \
	$(wildcard system/assets/icons/tabler/svg/*.svg) system/assets/icons/tabler/LICENSE \
	tools/stage-icons.sh tools/stage-root.sh tools/stage-fonts.sh

export ASSETS_DIR
export MYOS_PROGRAMS := $(APPS)

QEMU ?= qemu-system-x86_64
QEMU_ACCEL ?= tcg
# max: RDRAND/RDSEED for the entropy pool (TCG has them); KVM passes the host CPU
QEMU_CPU ?= $(if $(filter kvm,$(QEMU_ACCEL)),host,max)
QEMU_DISPLAY ?= default
QEMU_NET ?= user
MEM ?= 1G
SMP_CORES ?= 4
SMP_THREADS ?= 2
TAP ?= tap0
NET_IP ?= 192.168.56.2/24
NET_GW ?= 192.168.56.1
NET_DEV ?= e1000e
NET_MAC ?= 52:54:00:12:34:56
OVMF_CODE ?= $(firstword $(wildcard /usr/share/edk2/ovmf/OVMF_CODE.fd /usr/share/OVMF/OVMF_CODE_4M.fd /usr/share/OVMF/OVMF_CODE.fd))
OVMF_VARS ?= $(firstword $(wildcard /usr/share/edk2/ovmf/OVMF_VARS.fd /usr/share/OVMF/OVMF_VARS_4M.fd /usr/share/OVMF/OVMF_VARS.fd))
QEMU_VARS := $(BUILD)/ovmf_vars.fd

ifeq ($(QEMU_NET),tap)
QEMU_NETDEV := tap,id=n0,ifname=$(TAP),script=no,downscript=no
NETWORK_BOOT_ARGS := ip=$(NET_IP) gw=$(NET_GW)
else ifeq ($(QEMU_NET),user)
QEMU_NETDEV := user,id=n0
else
$(error QEMU_NET must be user or tap)
endif

.PHONY: image disk-files loader run qemu-debug usb usb-init disk disk-init disk-space disk-remove boot-install boot-remove tap-nat
image: $(IMAGE)

$(EFI_LOADER): $(LOADER_FILES)
	$(call begin_step,Boot loader,Building the UEFI boot loader)
	$(CARGO_ENV) $(CARGO) build --quiet --manifest-path $(LOADER_DIR)/Cargo.toml --locked --release \
		--target x86_64-unknown-uefi --features qemu-framebuffer --target-dir $(BUILD)/uefi
	$(end_step)

loader: $(EFI_LOADER)

export MYOS_IMAGE_BOOT_ARGS := $(strip $(BOOT_ARGS) $(NETWORK_BOOT_ARGS))

$(BUILD)/boot.cfg: FORCE
	@mkdir -p $(dir $@)
	@printf '%s' "$$MYOS_IMAGE_BOOT_ARGS" > $@.tmp
	@if cmp -s $@.tmp $@; then rm -f $@.tmp; else mv $@.tmp $@; fi

# Image settings are independent of the compiler configuration. Command-line
# overrides must rebuild the image even when all binaries are up to date.
$(BUILD)/image-settings: FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' '$(IMAGE_SIZE) $(IMAGE_FS)' > $@.tmp
	@if cmp -s $@.tmp $@; then rm -f $@.tmp; else mv $@.tmp $@; fi

IMAGE_INPUTS := $(KERNEL_BIN) $(EFI_LOADER) $(APPS) $(ROOTFS_FILES) $(RESOURCE_FILES) $(CONFIG_MK)
$(IMAGE): $(IMAGE_INPUTS) $(BUILD)/boot.cfg $(BUILD)/image-settings tools/make-disk.sh tools/disk-layout.sh platforms/x86_64/image.mk
	$(call begin_step,Disk image,Making $@)
	BOOT_ARGS="$$(cat $(BUILD)/boot.cfg)" bash tools/make-disk.sh $@ $(IMAGE_SIZE) $(IMAGE_FS)
	$(end_step)

# Everything that goes onto a disk, for make usb and make disk
disk-files: $(IMAGE_INPUTS)

$(QEMU_VARS): $(OVMF_VARS)
	@test -n "$(OVMF_CODE)" && test -n "$(OVMF_VARS)" || { echo "Install OVMF or set OVMF_CODE and OVMF_VARS"; exit 1; }
	cp "$(OVMF_VARS)" $@

QEMU_ARGS = -machine q35 -device intel-iommu,aw-bits=48,caching-mode=on -accel $(QEMU_ACCEL) -cpu $(QEMU_CPU) \
	-smp cores=$(SMP_CORES),threads=$(SMP_THREADS) -m $(MEM) -vga std -display $(QEMU_DISPLAY) \
	-drive if=pflash,format=raw,readonly=on,file="$(OVMF_CODE)" \
	-drive if=pflash,format=raw,file=$(QEMU_VARS) \
	-drive file=$(IMAGE),format=raw,if=none,id=nvmedisk -device nvme,drive=nvmedisk,serial=MYOS0001 \
	-netdev $(QEMU_NETDEV) -device $(NET_DEV),netdev=n0,mac=$(NET_MAC) -serial stdio

run: image $(QEMU_VARS)
	$(QEMU) $(QEMU_ARGS)

qemu-debug: image $(QEMU_VARS)
	$(QEMU) $(QEMU_ARGS) -no-reboot -d int,cpu_reset -D $(BUILD)/qemu-debug.log -s

# The root filesystem usb-init makes, 32 or ext4; usb keeps the one of the drive
USB_FS ?= $(IMAGE_FS)
usb-init usb disk-init disk: $(IMAGE_INPUTS) tools/migrate-root.sh tools/disk-layout.sh tools/disk-common.sh
usb-init:
	USB_FS=$(USB_FS) bash tools/usb.sh init $(DEV)
usb:
	bash tools/usb.sh update

# MyOS on its own partition of the disk of this PC: disk-space frees SIZE GiB of the Linux root
SIZE ?= 20
disk-space:
	bash tools/disk-install.sh space $(SIZE)
disk-init:
	bash tools/disk-install.sh init
disk:
	bash tools/disk-install.sh update
disk-remove:
	bash tools/disk-install.sh remove

# The boot menu on the disk of this PC (ESP=/boot/efi: which EFI partition)
boot-install: $(EFI_LOADER)
	bash tools/boot-install.sh install
boot-remove:
	bash tools/boot-install.sh remove

TAP_PREFIX = $(if $(findstring /,$(NET_IP)),$(lastword $(subst /, ,$(NET_IP))),24)
tap-nat:
	sudo sh tools/tap-nat.sh $(TAP) $(NET_GW)/$(TAP_PREFIX) $(shell id -un)
