#!/bin/sh
# Export headers to /system/sdk (the equivalent of /usr/include), not to sdk/usr/include.
# Development-only link files are separate from the runtime shared libraries.
set -eu
sysroot=$1/usr
resources=$2
root=$3/system
sdk=$root/sdk
dev=$root/libdev
rt=$root/libs/clang

# The compiler port owns sdk/clang and its stamp. Recreate everything else
# so removed or replaced headers and libraries do not survive a rebuild.
mkdir -p "$sdk"
find "$sdk" -mindepth 1 -maxdepth 1 ! -name clang -exec rm -rf {} +
rm -rf "$dev" "$rt"
mkdir -p "$dev" "$rt"
cp -RL "$sysroot/include/." "$sdk/"
# The native headers complement musl. Never replace standard libc headers.
for dir in lib/libmyos/compat lib/*/include kernel/include/shared; do
    [ -d "$dir" ] || continue
    cp -Rn "$dir/." "$sdk/"
done
# Link names must be actual files on FAT. Dereference symlinks, and preserve
# linker scripts such as libc++.so which refer to the runtime libraries.
for file in "$sysroot/lib/"*.a "$sysroot/lib/"*.o "$sysroot/lib/"*.so; do
    [ -f "$file" ] || continue
    cp -L "$file" "$dev/"
done
cp -RL "$resources/lib" "$rt/"
[ -f "$sdk/clang/stddef.h" ]
[ -f "$sdk/stdio.h" ]
[ -f "$sdk/c++/v1/vector" ]
[ -f "$dev/Scrt1.o" ]
[ -f "$dev/libc.a" ]
[ -f "$rt/lib/x86_64-unknown-linux-musl/libclang_rt.builtins.a" ]
