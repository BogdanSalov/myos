#!/bin/sh
# Cross-build upstream packages in isolation. Never execute MyOS binaries on the host.
set -eu
die() { echo "$PORT_NAME: $*" >&2; exit 1; }
logged() {
    log=$1
    shift
    "$@" > "$log" 2>&1 || { tail -n 100 "$log" >&2; die "see $log"; }
}
unset CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH LIBRARY_PATH CMAKE_PREFIX_PATH
unset PKG_CONFIG_PATH PKG_CONFIG_DIR
sdk=$MUSL_SYSROOT/usr
mkdir -p "$PORT_WORK"
rm -rf "$PORT_WORK/src" "$PORT_WORK/stage" "$PORT_WORK/shared" "$PORT_WORK/static" "$PORT_WORK/host"
cp -R "$PORT_SRC" "$PORT_WORK/src"
src=$PORT_WORK/src
stage=$PORT_WORK/stage
mkdir -p "$stage"
export PKG_CONFIG_LIBDIR="$sdk/lib/pkgconfig:$sdk/share/pkgconfig"
export PKG_CONFIG_SYSROOT_DIR="$MUSL_SYSROOT"
# CMake sees the Linux-shaped POSIX ABI of the SDK, not the build host's libraries.
# Runtime paths are MyOS paths; all find operations for headers/libraries/packages
# are restricted to the target sysroot.
cat > "$PORT_WORK/toolchain.cmake" <<EOF
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR "$ARCH")
set(CMAKE_C_COMPILER "$MUSL_CC")
set(CMAKE_CXX_COMPILER "$MUSL_CXX")
set(CMAKE_AR "$AR")
set(CMAKE_SYSROOT "$MUSL_SYSROOT")
set(CMAKE_FIND_ROOT_PATH "$MUSL_SYSROOT" "$sdk")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
set(CMAKE_PREFIX_PATH "$sdk")
set(CMAKE_C_FLAGS_INIT "$PORT_CFLAGS -I$sdk/include")
set(CMAKE_CXX_FLAGS_INIT "$PORT_CFLAGS -I$sdk/include")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "-L$sdk/lib -Wl,-rpath-link,$sdk/lib -Wl,-z,defs")
set(CMAKE_EXE_LINKER_FLAGS_INIT "-L$sdk/lib -Wl,-rpath-link,$sdk/lib")
EOF
cmake_build() {
    mode=$1
    source=$2
    shift 2
    shared=ON
    [ "$mode" != static ] || shared=OFF
    obj=$PORT_WORK/$mode
    logged "$PORT_WORK/$mode-configure.log" cmake -S "$source" -B "$obj" \
        -DCMAKE_TOOLCHAIN_FILE="$PORT_WORK/toolchain.cmake" \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/system \
        -DCMAKE_INSTALL_LIBDIR=libs -DCMAKE_INSTALL_INCLUDEDIR=include \
        -DCMAKE_INSTALL_BINDIR=bin -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
        -DCMAKE_INSTALL_RPATH="$MUSL_LIBDIR" -DCMAKE_SKIP_BUILD_RPATH=ON \
        -DBUILD_SHARED_LIBS="$shared" -DBUILD_TESTING=OFF "$@"
    logged "$PORT_WORK/$mode-build.log" cmake --build "$obj" --parallel "$PORT_JOBS"
    logged "$PORT_WORK/$mode-install.log" env DESTDIR="$stage" cmake --install "$obj"
}
case "$PORT_NAME" in
    sqlite)
        # The upstream Git checkout has generators, not the amalgamation.
        # Generate it with host tools first, then compile only the library for MyOS.
        mkdir -p "$PORT_WORK/host"
        cd "$PORT_WORK/host"
        logged "$PORT_WORK/host-configure.log" env CC=cc "$src/configure" --disable-tcl
        logged "$PORT_WORK/host-build.log" "$MAKE" -j"$PORT_JOBS" sqlite3.c sqlite3.h
        mkdir -p "$stage/system/include" "$stage/system/libs/pkgconfig"
        logged "$PORT_WORK/compile.log" "$MUSL_CC" $PORT_CFLAGS -fPIC \
            -DSQLITE_THREADSAFE=1 -DSQLITE_ENABLE_FTS5 -DSQLITE_ENABLE_RTREE \
            -DSQLITE_ENABLE_COLUMN_METADATA -DSQLITE_ENABLE_MATH_FUNCTIONS \
            -DSQLITE_ENABLE_DBSTAT_VTAB -DSQLITE_ENABLE_UNLOCK_NOTIFY \
            -c sqlite3.c -o sqlite3.o
        "$AR" rcs "$stage/system/libs/libsqlite3.a" sqlite3.o
        logged "$PORT_WORK/link.log" "$MUSL_CC" -shared -Wl,-z,defs \
            -Wl,-soname,libsqlite3.so.0 -o "$stage/system/libs/libsqlite3.so.0" sqlite3.o -lm -ldl -pthread
        ln -sf libsqlite3.so.0 "$stage/system/libs/libsqlite3.so"
        cp sqlite3.h "$src/src/sqlite3ext.h" "$stage/system/include/"
        cat > "$stage/system/libs/pkgconfig/sqlite3.pc" <<EOF
prefix=/system
libdir=/system/libs
includedir=/system/include
Name: SQLite
Description: SQL database engine
Version: $PORT_VERSION
Libs: -L/system/libs -lsqlite3
Libs.private: -lm -ldl -pthread
Cflags: -I/system/include
EOF
        ;;
    brotli)
        cmake_build shared "$src" -DBROTLI_BUILD_FOR_PACKAGE=ON -DBROTLI_BUILD_TOOLS=OFF -DBROTLI_DISABLE_TESTS=ON
        ;;
    zstd)
        # Upstream enables CXX unconditionally for contributed tests, even
        # when all tests/programs are disabled. libzstd itself is C and ASM.
        # Keep full C/ASM optimizations and do not make a C-only build
        # depend on the optional MyOS C++ SDK (clang >= 21).
        zcm=$src/build/cmake/CMakeLists.txt
        zflags=$src/build/cmake/CMakeModules/AddZstdCompilationFlags.cmake
        grep -Eq '^[[:space:]]+CXX[[:space:]]+# Testing contributed code' "$zcm" ||
            die "upstream zstd language declaration changed"
        sed -i '/^[[:space:]]*CXX[[:space:]]*# Testing contributed code/d' "$zcm"
        grep -Fq 'if (_CXX)' "$zflags" || die "upstream zstd flag checks changed"
        # No C++ compiler flag checks are meaningful in this C-only project.
        # Preserve the noexecstack requirement for its C/ASM objects.
        sed -i \
            -e 's/if (_CXX)/if (_CXX AND CMAKE_CXX_COMPILER_LOADED)/' \
            -e 's/CMAKE_CXX_COMPILER_ID/CMAKE_C_COMPILER_ID/g' \
            -e 's/if (${CXX_FLAG_WA_NOEXECSTACK})/if (C_FLAG_WA_NOEXECSTACK)/' \
            "$zflags"
        cmake_build shared "$src/build/cmake" -DZSTD_BUILD_SHARED=ON -DZSTD_BUILD_STATIC=ON \
            -DZSTD_BUILD_PROGRAMS=OFF -DZSTD_BUILD_TESTS=OFF -DZSTD_BUILD_CONTRIB=OFF -DZSTD_MULTITHREAD_SUPPORT=ON
        ;;
    fast_float)
        cmake_build shared "$src" -DFASTFLOAT_TEST=OFF -DFASTFLOAT_INSTALL=ON
        ;;
    zmij)
        cmake_build static "$src" -DZMIJ_TEST=OFF -DZMIJ_EXAMPLE=OFF
        cmake_build shared "$src" -DZMIJ_TEST=OFF -DZMIJ_EXAMPLE=OFF
        ;;
    simdutf)
        cmake_build static "$src" -DSIMDUTF_TESTS=OFF -DSIMDUTF_TOOLS=OFF -DSIMDUTF_BENCHMARKS=OFF
        cmake_build shared "$src" -DSIMDUTF_TESTS=OFF -DSIMDUTF_TOOLS=OFF -DSIMDUTF_BENCHMARKS=OFF
        ;;
    xz)
        for mode in static shared; do
            cmake_build "$mode" "$src" -DXZ_TOOL_XZ=OFF -DXZ_TOOL_XZDEC=OFF \
                -DXZ_TOOL_LZMADEC=OFF -DXZ_TOOL_LZMAINFO=OFF -DXZ_TOOL_SCRIPTS=OFF \
                -DXZ_DOC=OFF -DXZ_NLS=OFF -DXZ_THREADS=posix -DXZ_SYMBOL_VERSIONING=generic
        done
        ;;
    bzip2)
        # bzip2 1.0.8 upstream C sources, shared SONAME compatible with 1.0.
        mkdir -p "$stage/system/libs/pkgconfig" "$stage/system/include" "$PORT_WORK/bzobj"
        cd "$PORT_WORK/bzobj"
        for unit in blocksort huffman crctable randtable compress decompress bzlib; do
            "$MUSL_CC" $PORT_CFLAGS -fPIC -I"$src" -c "$src/$unit.c" -o "$unit.o"
        done
        "$AR" rcs "$stage/system/libs/libbz2.a" ./*.o
        "$MUSL_CC" -shared -Wl,-z,defs -Wl,-soname,libbz2.so.1.0 \
            -o "$stage/system/libs/libbz2.so.1.0" ./*.o
        ln -sf libbz2.so.1.0 "$stage/system/libs/libbz2.so"
        cp "$src/bzlib.h" "$stage/system/include/"
        cat > "$stage/system/libs/pkgconfig/bzip2.pc" <<EOF
prefix=/system
libdir=/system/libs
includedir=/system/include
Name: bzip2
Description: bzip2 compression library
Version: $PORT_VERSION
Libs: -L/system/libs -lbz2
Cflags: -I/system/include
EOF
        ;;
    libarchive)
        cmake_build shared "$src" -DENABLE_TEST=OFF -DENABLE_TAR=OFF \
            -DENABLE_CPIO=OFF -DENABLE_CAT=OFF -DENABLE_UNZIP=OFF \
            -DENABLE_XATTR=OFF -DENABLE_ACL=OFF -DENABLE_ICONV=ON \
            -DENABLE_OPENSSL=OFF -DENABLE_MBEDTLS=OFF -DENABLE_NETTLE=OFF \
            -DENABLE_LIBB2=OFF -DENABLE_LZ4=OFF -DENABLE_LZO=OFF \
            -DENABLE_LZMA=ON -DENABLE_BZip2=ON -DENABLE_LIBXML2=OFF \
            -DENABLE_EXPAT=OFF -DENABLE_PCREPOSIX=OFF -DENABLE_PCRE2POSIX=OFF \
            -DENABLE_LIBGCC=OFF -DENABLE_ZLIB=ON -DENABLE_ZSTD=ON \
            -DZLIB_ROOT="$sdk" -DZLIB_LIBRARY="$sdk/lib/libz.so" \
            -DZLIB_INCLUDE_DIR="$sdk/include" -DZSTD_LIBRARY="$sdk/lib/libzstd.so" \
            -DZSTD_INCLUDE_DIR="$sdk/include" \
            -DLIBLZMA_LIBRARY="$sdk/lib/liblzma.so" -DLIBLZMA_INCLUDE_DIR="$sdk/include" \
            -DBZIP2_LIBRARY_RELEASE="$sdk/lib/libbz2.so" -DBZIP2_INCLUDE_DIR="$sdk/include"
        # Upstream CMake's .pc generator hardcodes lib, not CMAKE_INSTALL_LIBDIR.
        sed -i 's|^libdir=.*|libdir=/system/libs|' "$stage/system/libs/pkgconfig/libarchive.pc"
        ;;
    libjpeg-turbo)
        cmake_build shared "$src" -DENABLE_SHARED=ON -DENABLE_STATIC=ON \
            -DWITH_TOOLS=OFF -DWITH_TESTS=OFF -DWITH_TURBOJPEG=ON -DWITH_SIMD=ON \
            -DWITH_SYSTEM_ZLIB=ON -DWITH_SYSTEM_SPNG=OFF -DZLIB_ROOT="$sdk" \
            -DRIGHT_SHIFT_IS_UNSIGNED=0 -DRIGHT_SHIFT_IS_UNSIGNED_COMPILES=TRUE
        ;;
    libwebp)
        for mode in static shared; do
            cmake_build "$mode" "$src" -DWEBP_BUILD_ANIM_UTILS=OFF \
                -DWEBP_BUILD_CWEBP=OFF -DWEBP_BUILD_DWEBP=OFF -DWEBP_BUILD_GIF2WEBP=OFF \
                -DWEBP_BUILD_IMG2WEBP=OFF -DWEBP_BUILD_VWEBP=OFF -DWEBP_BUILD_WEBPINFO=OFF \
                -DWEBP_BUILD_WEBPMUX=OFF -DWEBP_BUILD_EXTRAS=OFF -DWEBP_BUILD_LIBWEBPMUX=ON \
                -DWEBP_USE_THREAD=ON -DWEBP_ENABLE_SIMD=ON
        done
        ;;
    *) die "unknown port" ;;
esac
install=$stage/system
for h in $PORT_HEADERS; do
    [ -f "$install/include/$h" ] || die "missing installed header $h"
done
# Check SONAME and dependencies for the exact runtime filenames. FAT gets
# just the SONAME, not the development symlinks or redundant copies.
for soname in $PORT_SONAMES; do
    so=$install/libs/$soname
    [ -f "$so" ] || die "missing installed $soname"
    "$READELF" -h "$so" > "$PORT_WORK/$soname.header"
    grep -Eq 'Type:.*DYN' "$PORT_WORK/$soname.header" || die "not a shared ELF: $soname"
    "$READELF" -d "$so" > "$PORT_WORK/$soname.dynamic"
    grep -F '(SONAME)' "$PORT_WORK/$soname.dynamic" | grep -Fq "[$soname]" || die "bad SONAME for $soname"
    for needed in $(sed -n 's/.*(NEEDED).*\[\([^]]*\)\].*/\1/p' "$PORT_WORK/$soname.dynamic"); do
        case "$needed" in
            libc.so|libc++.so.1|libc++abi.so.1|libunwind.so.1) ;;
            *) [ -f "$install/libs/$needed" ] || [ -f "$sdk/lib/$needed" ] ||
                die "unexpected dependency $needed in $soname" ;;
        esac
    done
    for path in $(sed -n 's/.*(\(RPATH\|RUNPATH\)).*\[\([^]]*\)\].*/\2/p' "$PORT_WORK/$soname.dynamic"); do
        [ "$path" = "$MUSL_LIBDIR" ] || die "host runtime path $path"
    done
done
if [ "$PORT_NAME" = libarchive ]; then
    for needed in libz.so.1 libzstd.so.1 liblzma.so.5 libbz2.so.1.0; do
        grep -F '(NEEDED)' "$PORT_WORK/libarchive.so.13.dynamic" | grep -Fq "[$needed]" ||
            die "missing compression dependency $needed"
    done
fi
# Publish relocatable upstream CMake package files and pkg-config files along
# with archives and headers. /system/libs aliases exist only in the host SDK.
mkdir -p "$sdk/include" "$sdk/lib" "$sdk/share" "$MUSL_SYSROOT/system" "$ROOTFS$MUSL_LIBDIR" "$ROOTFS/system/licenses"
# These aliases are identical for all ports and are for the host SDK only.
ln -sfn ../usr/lib "$MUSL_SYSROOT/system/libs"
ln -sfn ../usr/include "$MUSL_SYSROOT/system/include"
ln -sfn ../usr/share "$MUSL_SYSROOT/system/share"
ln -sfn lib "$sdk/libs"
cp -R "$install/include/." "$sdk/include/"
[ ! -d "$install/libs" ] || cp -R "$install/libs/." "$sdk/lib/"
[ ! -d "$install/share" ] || cp -R "$install/share/." "$sdk/share/"
for soname in $PORT_SONAMES; do
    cp -L "$install/libs/$soname" "$ROOTFS$MUSL_LIBDIR/$soname"
done
# SQLite is public domain. Its source-tree LICENSE may not exist.
license=
for file in LICENSE LICENSE.md LICENSE.txt LICENSE-MIT LICENSE-APACHE LICENSE-BOOST COPYING COPYING.txt; do
    if [ -f "$src/$file" ]; then license=$src/$file; break; fi
done
if [ "$PORT_NAME" = sqlite ]; then
    printf '%s\n' 'SQLite is dedicated to the public domain. See https://sqlite.org/copyright.html' \
        > "$ROOTFS/system/licenses/$PORT_NAME.txt"
else
    [ -n "$license" ] || die "upstream license not found"
    cp "$license" "$ROOTFS/system/licenses/$PORT_NAME.txt"
    for file in LICENSE-MIT LICENSE-APACHE LICENSE-BOOST; do
        if [ -f "$src/$file" ] && [ "$src/$file" != "$license" ]; then
            printf '\n' >> "$ROOTFS/system/licenses/$PORT_NAME.txt"
            cat "$src/$file" >> "$ROOTFS/system/licenses/$PORT_NAME.txt"
        fi
    done
    if [ "$PORT_NAME" = xz ]; then
        for file in COPYING.0BSD COPYING.LGPLv2.1 COPYING.GPLv2 COPYING.GPLv3; do
            if [ -f "$src/$file" ]; then
                printf '\n' >> "$ROOTFS/system/licenses/$PORT_NAME.txt"
                cat "$src/$file" >> "$ROOTFS/system/licenses/$PORT_NAME.txt"
            fi
        done
    fi
    if [ "$PORT_NAME" = libwebp ] && [ -f "$src/PATENTS" ]; then
        printf '\n' >> "$ROOTFS/system/licenses/$PORT_NAME.txt"
        cat "$src/PATENTS" >> "$ROOTFS/system/licenses/$PORT_NAME.txt"
    fi
    if [ "$PORT_NAME" = libjpeg-turbo ]; then
        for file in README.ijg LICENSE.md; do
            if [ -f "$src/$file" ] && [ "$src/$file" != "$license" ]; then
                printf '\n' >> "$ROOTFS/system/licenses/$PORT_NAME.txt"
                cat "$src/$file" >> "$ROOTFS/system/licenses/$PORT_NAME.txt"
            fi
        done
    fi
fi
