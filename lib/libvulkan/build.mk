VULKAN_C := lib/libvulkan/instance.c lib/libvulkan/device.c lib/libvulkan/memory.c lib/libvulkan/command.c lib/libvulkan/dispatch.c lib/libvulkan/backend/registry.c lib/libvulkan/backend/cpu.c lib/libvulkan/backend/amd.c
$(eval $(call musl_shlib,vulkan,$(VULKAN_C),))
VULKAN_HEADERS := $(call third_party,vulkan-headers)/include
VULKAN_HEADER_STAMP := $(call port_stamp,vulkan-headers)
$(VULKAN_HEADER_STAMP): $(MUSL_CC) $(MUSL_STAMP) $(THIRD_PARTY_STAMP) lib/libvulkan/build.mk
	mkdir -p $(MUSL_SYSROOT)/usr/include
	cp -R $(VULKAN_HEADERS)/. $(MUSL_SYSROOT)/usr/include/
	touch $@
ROOTFS_FILES += $(VULKAN_HEADER_STAMP)
$(patsubst %.c,$(MUSL_OBJ)/%.o,$(VULKAN_C)): $(VULKAN_HEADER_STAMP)
$(patsubst %.c,$(MUSL_OBJ)/%.o,$(VULKAN_C)): private MUSL_CFLAGS += -I$(VULKAN_HEADERS) -fvisibility=hidden
# Public entrypoints carry default visibility explicitly.
