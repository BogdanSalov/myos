#!/bin/sh
# Writes the compiler of the programs, build/musl/musl-clang: a script that runs clang
# for MyOS instead of the build machine, like the musl-gcc of a Linux distribution. Its
# options are the ones of clang: -static, -static-pie, -shared, -c... Called as
# musl-clang++ it compiles C++ with the libc++ of the sysroot (lib/libcxx/build.mk).
# Usage: tools/musl-clang.sh <clang> <ld.lld> <target> <sysroot> <resource dir> <dynamic linker in MyOS>
set -e
[ $# = 6 ] || { echo "usage: $0 <clang> <ld.lld> <target> <sysroot> <resource dir> <ldso>" >&2; exit 1; }
cat <<END
#!/bin/sh
# clang for the programs of MyOS, made by tools/musl-clang.sh
# $("$1" --version | head -n 1)

# clang would name /lib/ld-musl-x86_64.so.1. A program linked at a fixed address starts at
# 8 MB: what is below is the kernel's
interpreter="-Wl,-dynamic-linker,$6"
base=
for arg in "\$@"; do
    case "\$arg" in
        -static)         interpreter= base=-Wl,--image-base=0x800000 ;;
        -no-pie|-nopie)  base=-Wl,--image-base=0x800000 ;;
        -static-pie)     interpreter= base= ;;
        -shared|-r)      interpreter= ;;
    esac
done
language=--unwindlib=none
case "\${0##*/}" in
    *++) language="--driver-mode=g++ -stdlib=libc++ -stdlib++-isystem $4/usr/include/c++/v1 --unwindlib=libunwind" ;;
esac
exec "$1" --no-default-config --target=$3 --start-no-unused-arguments "--sysroot=$4" "--gcc-toolchain=$4" \\
    -resource-dir "$5" "--ld-path=$2" --rtlib=compiler-rt \$interpreter \$base \$language --end-no-unused-arguments "\$@"
END
