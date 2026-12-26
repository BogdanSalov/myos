# Programs and libraries of other people that are built by their own build system
# (configure, CMake, make), not by rules here: curl, Git, SQLite, libarchive...
# tools/port.sh does the work. A port is a line in third_party/sources.cfg, its name in
# lib/build.mk and
#   <directory>/port.sh   how it is built (what it can use: tools/port.sh)
#   <directory>/build.mk  $(eval $(call port,name,files on the disk,needs,more files))
#     files   paths from the root of the disk; a library: system/libs/<SONAME>
#     needs   installed in the sysroot before it: other ports, zlib, mbedtls, libcxx
#     more    files of this repository it is made from
# Headers and libraries go into the musl sysroot like the ones of zlib, the files of the
# disks into $(ROOTFS). What was built is kept in external/<name>: `make clean`, new files
# in lib/musl/overlay or another size of the image only copy it again.
port_stamp = $(BUILD)/musl/$(1)-installed
# Without the option that depends on the terminal (tools/build.mk): it is no other build
PORT_CFLAGS = $(strip $(OPT_CFLAGS) $(ARCH_CFLAGS) $(filter-out -fdiagnostics-color=%,$(EXTRA_CFLAGS)))

# The + gives the port the job server of this make: all of them together start as many
# compilers as -j says. make -n runs such a line, too; tools/port.sh does nothing then
port = $(call port_rule,$(1),$(addprefix $(ROOTFS)/,$(2)),$(3),$(4),$(dir $(lastword $(MAKEFILE_LIST)))port.sh,$(2))
define port_rule
ROOTFS_FILES += $(2) $(call port_stamp,$(1))
$(2) $(call port_stamp,$(1)) &: $(foreach n,$(3),$(call port_stamp,$(n))) $(MUSL_CC) $(MUSL_STAMP) \
		$(THIRD_PARTY_STAMP) $(CONFIG_MK) lib/ports.mk tools/port.sh $(5) $(4)
	$$(call begin_step,Ports,Building $(1))
	+PORT_FILES="$(6)" PORT_NEEDS="$(3)" PORT_KEY_FILES="$(4)" PORT_CFLAGS="$$(PORT_CFLAGS)" \
		BUILD="$(BUILD)" ROOTFS="$(ROOTFS)" STAMP="$(call port_stamp,$(1))" \
		MUSL_SYSROOT="$(MUSL_SYSROOT)" MUSL_CC="$(MUSL_CC)" MUSL_CXX="$(MUSL_CXX)" MUSL_LDSO="$(MUSL_LDSO)" \
		ARCH="$(ARCH)" TRIPLE="$(ARCH_TRIPLE)" CC="$(CC)" LD="$(LD_PATH)" AR="$(AR)" NM="$(NM)" \
		READELF="$(ARCH_READELF)" MAKE="$$(MAKE)" sh tools/port.sh $(1) $(5)
	$$(end_step)
endef
