# zstd's rule is included later in alphabetical order: defer that variable.
# The literal stamp path also avoids expansion order coupling between ports.
$(eval $(call browser_dependency,libarchive,libarchive.so.13,archive.h archive_entry.h,libarchive.a libarchive.so lib/pkgconfig/libarchive.pc,,$(ZLIB_STAMP) $(BUILD)/musl/zstd-installed))
