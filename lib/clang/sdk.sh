#!/bin/sh
# /system/sdk is the include directory; ALL libraries and CRT files live in
# /system/libs. Do not remove or replace runtime libraries installed by other ports.
set -eu
sysroot=$1/usr
resources=$2
root=$3/system
manifest=$4
sdk=$root/sdk
libs=$root/libs
rt=$libs/clang

# The compiler port owns sdk/clang. Remove only development files installed
# by this script on the preceding build, and only if their contents are unchanged.
# A runtime library subsequently installed by a port must survive.
if [ -f "$manifest" ]; then
    while read -r hash name; do
        case "$name" in *.a|*.o|*.so) ;; *) continue ;; esac
        case "$name" in */*) continue ;; esac
        file=$libs/$name
        [ -f "$file" ] || continue
        [ "$(sha256sum "$file" | cut -d ' ' -f1)" != "$hash" ] || rm -f "$file"
    done < "$manifest"
fi
mkdir -p "$(dirname "$manifest")" "$sdk" "$libs"
: > "$manifest.tmp"
find "$sdk" -mindepth 1 -maxdepth 1 ! -name clang -exec rm -rf {} +
# Migrate staging trees from the initial native-Clang layout.
rm -rf "$root/libdev" "$rt"
mkdir -p "$rt"
cp -RL "$sysroot/include/." "$sdk/"
for dir in lib/libmyos/compat lib/*/include kernel/include/shared; do
    [ -d "$dir" ] || continue
    cp -Rn "$dir/." "$sdk/"
done

for file in "$sysroot/lib/"*.a "$sysroot/lib/"*.o "$sysroot/lib/"*.so; do
    [ -f "$file" ] || continue
    name=$(basename "$file")
    out=$libs/$name
    # Existing runtime binaries (e.g. unversioned MyOS shared libraries)
    # take priority over development link names.
    [ ! -e "$out" ] || continue
    case "$name" in
        libc.so)
            # musl's dynamic linker is also libc; don't put a second ELF
            # copy of it on the disk. Use a link-time alias instead.
            printf 'INPUT ( ld-musl-x86_64.so.1 )\n' > "$out" ;;
        *.so)
            if [ -L "$file" ]; then
                # FAT has no symlinks. LLD resolves this alias to the actual
                # versioned runtime library using its library search path.
                target=$(basename "$(readlink -f "$file")")
                [ "$target" != "$name" ] || exit 1
                printf 'INPUT ( %s )\n' "$target" > "$out"
            else
                # Preserve existing linker scripts such as libc++.so.
                cp "$file" "$out"
            fi ;;
        *) cp -L "$file" "$out" ;;
    esac
    printf '%s %s\n' "$(sha256sum "$out" | cut -d ' ' -f1)" "$name" >> "$manifest.tmp"
done
cp -RL "$resources/lib" "$rt/"
[ -f "$sdk/clang/stddef.h" ]
[ -f "$sdk/stdio.h" ]
[ -f "$sdk/c++/v1/vector" ]
[ -f "$libs/Scrt1.o" ]
[ -f "$libs/libc.a" ]
[ -f "$rt/lib/x86_64-unknown-linux-musl/libclang_rt.builtins.a" ]
mv "$manifest.tmp" "$manifest"
