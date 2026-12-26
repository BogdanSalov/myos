#!/bin/sh
# A gcc specs file that compiles and links against a musl install dir (include/
# and lib/ are enough: no musl-gcc needed). The same as musl's own
# tools/musl-gcc.specs.sh, with the paths of this machine and MyOS's interpreter.
# Usage: tools/musl-specs.sh <musl dir> <dynamic linker path in MyOS> [c++] > file.specs
# `gcc -specs file.specs` then works like musl-gcc (-static, -static-pie, -shared, PIE).
# With c++ for g++ (`g++ -specs file.specs -nostdlib++`): libc++, libc++abi and libunwind
# of <musl dir> (lib/libcxx/build.mk) instead of libstdc++ and the unwinder of gcc.
# The link spec replaces gcc's own, so it must say what -static-pie means itself
# (-static -pie --no-dynamic-linker): musl's spec doesn't, and -static-pie then
# gave a dynamic PIE (gcc with default PIE) or a non-PIE at 0x400000 (Fedora)
set -e
dir=${1:?usage: $0 <musl dir> <ldso>}
ldso=${2:?usage: $0 <musl dir> <ldso>}
language=${3-c}
case "$dir" in
    *" "*) echo "$0: the musl dir must not contain spaces (gcc specs): $dir" >&2; exit 1 ;;
esac
inc="$dir/include"
lib="$dir/lib"
headers="-nostdinc -isystem $inc -isystem include%s"
# Two unwinders in one program can't see each other's frames: libgcc_eh only without
# libunwind
libgcc="libgcc.a%s %:if-exists(libgcc_eh.a%s)"
libs=
if [ "$language" = c++ ]; then
    # libc++'s headers wrap the ones of the C library, so they come first
    headers="-nostdinc -isystem $inc/c++/v1 -isystem $inc -isystem include%s"
    libgcc="libgcc.a%s"
    libs="*lib:
%{static|static-pie:-lc++ -lc++abi -lunwind;:--push-state --as-needed -rpath-link $lib -lc++ -lc++abi -lunwind --pop-state} -lc

*cc1plus:
$headers

"
fi
cat <<SPECS
%rename cpp_options old_cpp_options

*cpp_options:
$headers %(old_cpp_options)

*cc1:
%(cc1_cpu) $headers

$libs*link_libgcc:
-L$lib -L .%s

*libgcc:
$libgcc

*startfile:
%{static-pie: $lib/rcrt1.o} %{!static-pie: %{!shared: $lib/Scrt1.o}} $lib/crti.o crtbeginS.o%s

*endfile:
crtendS.o%s $lib/crtn.o

*link:
-m elf_x86_64 --hash-style=gnu --eh-frame-hdr -nostdlib %{shared:-shared} %{!shared:%{!static:%{!static-pie:-dynamic-linker $ldso}}} %{static:-static} %{static-pie:-static -pie --no-dynamic-linker -z text} %{rdynamic:-export-dynamic}

*esp_link:


*esp_options:


*esp_cpp_options:


SPECS
