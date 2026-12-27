#!/bin/sh
# Fast host-only check of the launcher and flat SDK layout. It does NOT prove that
# LLVM itself builds or runs on MyOS.
set -eu
repo=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
for script in "$repo/lib/clang/port.sh" "$repo/lib/clang/sdk.sh" "$repo/tools/port.sh"; do
    sh -n "$script"
done
cat > "$tmp/real-clang" <<'EOF'
#!/bin/sh
printf '%s\n' "$@"
EOF
chmod +x "$tmp/real-clang"
cc -std=c11 -Wall -Wextra -Werror "-DREAL_CLANG=\"$tmp/real-clang\"" \
    "$repo/lib/clang/driver.c" -o "$tmp/clang"
cp "$tmp/clang" "$tmp/clang++"
has() { grep -Fxq -- "$1" "$tmp/args"; }
lacks() { ! has "$1"; }

"$tmp/clang" hello.c -o hello > "$tmp/args"
has --target=x86_64-linux-musl
has --ld-path=/system/bin/ld.lld
has -Wl,-dynamic-linker,/system/libs/ld-musl-x86_64.so.1
has /system/sdk
has /system/sdk/clang
has -resource-dir=/system/libs/clang
has -B/system/libs
has -L/system/libs
has --gcc-toolchain=/system/libs
lacks -B/system/libdev
lacks -L/system/libdev
lacks --driver-mode=g++
"$tmp/clang++" -c hello.cpp > "$tmp/args"
has --driver-mode=g++
has -stdlib++-isystem/system/sdk/c++/v1
lacks -Wl,-dynamic-linker,/system/libs/ld-musl-x86_64.so.1
"$tmp/clang" -static hello.c > "$tmp/args"
has -Wl,--image-base=0x800000
lacks -Wl,-dynamic-linker,/system/libs/ld-musl-x86_64.so.1
"$tmp/clang" -static-pie hello.c > "$tmp/args"
lacks -Wl,--image-base=0x800000
lacks -Wl,-dynamic-linker,/system/libs/ld-musl-x86_64.so.1
"$tmp/clang" -shared hello.c > "$tmp/args"
lacks -Wl,-dynamic-linker,/system/libs/ld-musl-x86_64.so.1
"$tmp/clang" -nostdinc -E hello.c > "$tmp/args"
lacks /system/sdk
lacks /system/sdk/clang
lacks -stdlib++-isystem/system/sdk/c++/v1
"$tmp/clang" -cc1 -version > "$tmp/args"
has -cc1
lacks --target=x86_64-linux-musl

# Make a minimal fake host sysroot. Standard musl headers win over the native
# kernel's equivalents; the libmyos compatibility header wins over kernel types.h.
cd "$tmp"
mkdir -p sysroot/usr/include/c++/v1 sysroot/usr/lib \
    resources/lib/x86_64-unknown-linux-musl disk/system/sdk/clang \
    lib/libmyos/compat lib/demo/include kernel/include/shared disk/system/libs disk/system/libdev
printf 'musl\n' > sysroot/usr/include/stdio.h
touch sysroot/usr/include/c++/v1/vector sysroot/usr/lib/Scrt1.o sysroot/usr/lib/libc.a
touch sysroot/usr/lib/libdemo.so.1 sysroot/usr/lib/libc.so
printf 'runtime library\n' > disk/system/libs/libdemo.so.1
printf 'native runtime\n' > disk/system/libs/libnative.so
printf 'other file\n' > sysroot/usr/lib/libnative.so
touch disk/system/libdev/stale.a
ln -s libdemo.so.1 sysroot/usr/lib/libdemo.so
touch resources/lib/x86_64-unknown-linux-musl/libclang_rt.builtins.a
touch disk/system/sdk/clang/stddef.h disk/system/sdk/stale.h
printf 'compat\n' > lib/libmyos/compat/types.h
printf 'kernel\n' > kernel/include/shared/types.h
printf 'kernel\n' > kernel/include/shared/stdio.h
touch lib/demo/include/demo.h

sh "$repo/lib/clang/sdk.sh" sysroot resources disk sdk.files
test "$(cat disk/system/sdk/stdio.h)" = musl
test "$(cat disk/system/sdk/types.h)" = compat
test -f disk/system/sdk/demo.h
test -f disk/system/sdk/clang/stddef.h
test -f disk/system/sdk/c++/v1/vector
test ! -e disk/system/sdk/usr
test ! -e disk/system/sdk/stale.h
test ! -e disk/system/libdev
test -f disk/system/libs/Scrt1.o
test -f disk/system/libs/libc.a
test "$(cat disk/system/libs/libdemo.so)" = 'INPUT ( libdemo.so.1 )'
test "$(cat disk/system/libs/libc.so)" = 'INPUT ( ld-musl-x86_64.so.1 )'
test "$(cat disk/system/libs/libdemo.so.1)" = 'runtime library'
test "$(cat disk/system/libs/libnative.so)" = 'native runtime'
test ! -L disk/system/libs/libdemo.so

# A second SDK install drops obsolete aliases but preserves runtime libraries,
# including a file that another port replaced after the previous SDK install.
rm sysroot/usr/lib/libdemo.so
printf 'replacement runtime\n' > disk/system/libs/libc.so
sh "$repo/lib/clang/sdk.sh" sysroot resources disk sdk.files
test ! -e disk/system/libs/libdemo.so
test "$(cat disk/system/libs/libdemo.so.1)" = 'runtime library'
test "$(cat disk/system/libs/libnative.so)" = 'native runtime'
test "$(cat disk/system/libs/libc.so)" = 'replacement runtime'
test -f disk/system/libs/libc.a
test -f disk/system/libs/clang/lib/x86_64-unknown-linux-musl/libclang_rt.builtins.a
echo "native-clang host checks passed"
