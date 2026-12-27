# Native LLVM tools. The normal OS still uses the small compiler-rt/libc++ checkout.
CLANG_PROGRAMS := clang clang++ ld.lld llvm-ar llvm-ranlib llvm-nm llvm-strip llvm-objcopy llvm-readelf llvm-objdump
$(eval $(call port,clang,$(addprefix system/bin/,$(CLANG_PROGRAMS)) system/libexec/clang system/sdk/clang/stddef.h,libcxx zlib zstd,lib/clang/driver.c lib/clang/build.mk))
