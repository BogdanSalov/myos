#!/bin/sh
# Builds musl for MyOS: static libc.a and the shared libc.so, which is also the
# dynamic linker. MyOS paths instead of musl's defaults:
#   the interpreter (PT_INTERP of every dynamic program)  /system/lib/ld-myos.so
#   the libraries the linker looks in                       /system/lib
#   a file with more directories (one per line or ':')     /config/ld.path
# Usage: tools/musl-build.sh <musl source dir> [install dir, default /home/bohdan/Завантажене/musl]
# The source dir is patched in place (ldso/dynlink.c, only once). Everything is
# installed into the install dir (include/, lib/, bin/musl-gcc); `make` takes it
# from there (MUSL_DIR) and the disks get lib/libc.so as /system/lib/libc.so and
# /system/lib/ld-myos.so (the same file).
# Overridable: MYOS_LIBDIR, MYOS_LDSO, MYOS_LDPATH_FILE
set -e

SRC=${1:?usage: $0 <musl source dir> [install dir]}
PREFIX=${2:-/home/bohdan/Завантажене/musl}
LIBDIR=${MYOS_LIBDIR:-/system/lib}
LDSO=${MYOS_LDSO:-$LIBDIR/ld-myos.so}
PATHFILE=${MYOS_LDPATH_FILE:-/config/ld.path}

[ -f "$SRC/ldso/dynlink.c" ] || { echo "$SRC: not a musl source tree" >&2; exit 1; }
mkdir -p "$PREFIX"
PREFIX=$(cd "$PREFIX" && pwd)
DL="$SRC/ldso/dynlink.c"

# The default library path, and the file with extra directories: musl builds its
# name from the linker's own directory (<dir>/../etc/ld-musl-x86_64.path); MyOS
# uses one fixed name (%.*s with precision 0 drops that prefix)
if grep -q '"/lib:/usr/local/lib:/usr/lib"' "$DL"; then
    sed -i \
        -e "s|\"/lib:/usr/local/lib:/usr/lib\"|\"$LIBDIR\"|" \
        -e "s|sizeof \"/etc/ld-musl-\" LDSO_ARCH \".path\"|sizeof \"$PATHFILE\"|" \
        -e "s|\"%\.\*s/etc/ld-musl-\" LDSO_ARCH \"\.path\",|\"%.*s$PATHFILE\",|" \
        -e "s|(int)prefix_len, prefix);|0, prefix);|" \
        "$DL"
    for want in "\"$LIBDIR\"" "\"%.*s$PATHFILE\"" "0, prefix);"; do
        grep -qF "$want" "$DL" || { echo "$DL: patch failed ($want), unknown musl version?" >&2; exit 1; }
    done
    echo "patched $DL: libraries in $LIBDIR, extra paths in $PATHFILE"
else
    echo "$DL: already patched"
fi

cd "$SRC"
# -fPIE: musl's libc.a gets position independent objects only when the compiler
# makes them by default (Debian/Ubuntu gcc does, Fedora's doesn't); static-pie
# programs (musltest-pie) can't be linked with any other libc.a
CFLAGS="-fPIE ${CFLAGS:-}" ./configure --prefix="$PREFIX" --syslibdir="$PREFIX/lib" --enable-shared --enable-static
# LDSO_PATHNAME goes into musl-gcc.specs: the PT_INTERP of the programs it links
make -j"$(nproc 2>/dev/null || echo 2)" LDSO_PATHNAME="$LDSO"
# install also makes a link named LDSO_PATHNAME to libc.so: the host has no
# /system, so it goes into the install dir (the specs file is built already)
make install LDSO_PATHNAME="$PREFIX/lib/$(basename "$LDSO")"
echo "musl installed in $PREFIX (dynamic linker for MyOS: $LDSO)"
