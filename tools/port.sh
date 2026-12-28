#!/bin/sh
# Builds a port with its own build system for MyOS and installs it. Called by lib/ports.mk:
#   tools/port.sh NAME RECIPE
# What was built is kept in external/<name>/built-<version>-<sum of build_key>, outside
# build/, and used again until something of build_key changes:
#   usr/   headers, libraries, pkg-config and CMake files for the musl sysroot
#   disk/  the files for the disks of MyOS
# The logs are in build/ports/<name>.
#
# The recipe (<directory>/port.sh) is read by this script. It sets
#   licenses      files of the sources, for /system/licenses/<name>.txt
#   port_build    a function that installs the port into $stage/usr (prefix /usr); the
#                 libraries of PORT_FILES are taken from there. Everything else for the
#                 disks it puts into $stage/disk itself
# and can use
#   $src $work $stage $sdk    its own copy of the sources, a directory for the build (the
#                             current one; objects in $work/obj), where to install to,
#                             usr/ of the sysroot
#   $version $root $CFLAGS $CPPFLAGS $LDFLAGS and the variables of lib/ports.mk
#   logged, submake, cmake_port, check_needed    below
# Nothing that is built here runs on this machine, and none of this machine's libraries
# may get into it (check_disk)
set -eu

name=${1:?usage: tools/port.sh NAME RECIPE} recipe=${2:?usage: tools/port.sh NAME RECIPE}
die() { echo "$name: $*" >&2; exit 1; }

# make -n, -q, -t: lib/ports.mk
flags=${MAKEFLAGS-}
flags=${flags%% *}
case "$flags" in
    -*|*=*) ;;
    *[nqt]*) exit 0 ;;
esac
# Of the options of our make only the jobs: names like V or ARCH mean something else in the
# makefiles of others. Without -j a port is built alone and takes all CPUs
jobs=
for word in ${MAKEFLAGS-}; do
    case "$word" in
        --) break ;;
        -j?*|--jobserver*) jobs="$jobs $word" ;;
    esac
done
unset MFLAGS MAKELEVEL MAKEOVERRIDES
export MAKEFLAGS="${jobs:- -j$(nproc 2>/dev/null || echo 2)}"
# Paths of this machine have no place in a build for MyOS
unset CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH LIBRARY_PATH CMAKE_PREFIX_PATH CMAKE_GENERATOR
unset PKG_CONFIG_PATH PKG_CONFIG_DIR DESTDIR

root=$PWD
MUSL_SYSROOT=$root/$MUSL_SYSROOT MUSL_CC=$root/$MUSL_CC MUSL_CXX=$root/$MUSL_CXX
sdk=$MUSL_SYSROOT/usr
work=$root/$BUILD/ports/$name
src=$work/src stage=$work/stage
version=$(sh tools/fetch.sh version "$name")
# Not the paths of this machine in the texts of assert()
CFLAGS="$PORT_CFLAGS -ffile-prefix-map=$src/=" CPPFLAGS=-I$sdk/include LDFLAGS="-L$sdk/lib -s -Wl,-z,defs"
export PKG_CONFIG_LIBDIR="$sdk/lib/pkgconfig" PKG_CONFIG_SYSROOT_DIR="$MUSL_SYSROOT"

# The compiler is not part of it: a new clang is no reason to build again
build_key() {
    sh tools/fetch.sh key "$name"
    sh tools/fetch.sh key musl
    for need in $PORT_NEEDS; do
        case "$need" in
            zlib|mbedtls|freetype) sh tools/fetch.sh key "$need" ;;
            libpng)       sh tools/fetch.sh key libpng ;;
            libcxx)       sh tools/fetch.sh key llvm ;;
            *)            head -n 1 "$(dirname "$STAMP")/$need-installed" ;;
        esac
    done
    # The number: one more when a change of this script changes what is built
    echo "1 $TRIPLE $MUSL_LDSO $PORT_CFLAGS $PORT_FILES"
    cat "$recipe" $PORT_KEY_FILES
}

# A step with its output in the log $work/$1.log; the end of the log when it fails
logged() {
    log=$work/$1.log
    shift
    "$@" > "$log" 2>&1 || { tail -n 40 "$log" >&2; die "failed, see $log"; }
}

submake() { "$MAKE" --no-print-directory "$@"; }

# cmake_port shared|static, directory with CMakeLists.txt, options...
cmake_port() {
    kind=$1 cmake_src=$2
    shift 2
    shared=ON
    [ "$kind" = shared ] || shared=OFF
    command -v cmake >/dev/null || die "cmake not found: install it on this machine"
    # The programs of MyOS are like the ones of Linux with musl; all it finds is in the sysroot
    cat > "$work/toolchain.cmake" <<END
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR "$ARCH")
set(CMAKE_C_COMPILER "$MUSL_CC")
set(CMAKE_CXX_COMPILER "$MUSL_CXX")
set(CMAKE_AR "$(command -v "$AR")")
set(CMAKE_SYSROOT "$MUSL_SYSROOT")
set(CMAKE_FIND_ROOT_PATH "$MUSL_SYSROOT")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
END
    logged "configure-$kind" cmake -S "$cmake_src" -B "$work/$kind" -G "Unix Makefiles" \
        -DCMAKE_TOOLCHAIN_FILE="$work/toolchain.cmake" -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_C_FLAGS_RELEASE="$CFLAGS -DNDEBUG" -DCMAKE_CXX_FLAGS_RELEASE="$CFLAGS -DNDEBUG" \
        -DCMAKE_SHARED_LINKER_FLAGS="$LDFLAGS" -DCMAKE_EXE_LINKER_FLAGS="$LDFLAGS" \
        -DCMAKE_INSTALL_PREFIX=/usr -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_SKIP_RPATH=ON \
        -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DBUILD_SHARED_LIBS=$shared -DBUILD_TESTING=OFF "$@"
    logged "make-$kind" submake -C "$work/$kind"
    logged "install-$kind" submake -C "$work/$kind" install DESTDIR="$stage"
}

needed() { "$READELF" -d "$1" | sed -n 's/.*(NEEDED).*\[\(.*\)\].*/\1/p'; }

# file, SONAMEs: a library that configure did not find is an error, not a missing feature
check_needed() {
    file=$1
    shift
    for soname in "$@"; do
        needed "$file" | grep -Fxq "$soname" || die "$(basename "$file") was built without $soname"
    done
}

# Every program and library for the disks is one for MyOS and finds its libraries there
check_disk() {
    for file in $(find "$stage/disk" -type f); do
        "$READELF" -h "$file" >/dev/null 2>&1 || continue
        for soname in $(needed "$file"); do
            [ "$soname" = libc.so ] || [ -f "$stage/disk/system/libs/$soname" ] || [ -f "$sdk/lib/$soname" ] ||
                die "$file needs $soname, MyOS has no such library"
        done
        ! "$READELF" -d "$file" | grep -Eq '\((RPATH|RUNPATH)\)' || die "$file has a RUNPATH"
        interpreter=$("$READELF" -l "$file" | sed -n 's/.*program interpreter: \(.*\)\]/\1/p')
        [ -z "$interpreter" ] || [ "$interpreter" = "$MUSL_LDSO" ] || die "$file wants $interpreter"
    done
}

# FAT has no links: a library goes there itself, under the name programs ask for
make_disk() {
    for file in $PORT_FILES; do
        case "$file" in
            system/libs/*)
                soname=${file##*/}
                [ -f "$stage/usr/lib/$soname" ] || die "the build made no $soname: another version? (its build.mk)"
                "$READELF" -d "$stage/usr/lib/$soname" | grep -Fq "soname: [$soname]" || die "$soname has another SONAME"
                mkdir -p "$stage/disk/system/libs"
                cp -L "$stage/usr/lib/$soname" "$stage/disk/system/libs/" ;;
        esac
    done
    mkdir -p "$stage/disk/system/licenses"
    for file in ${licenses:?no licenses in the recipe}; do
        [ -f "$src/$file" ] || die "no $file in the sources"
        cat "$src/$file"
        echo
    done > "$stage/disk/system/licenses/$name.txt"
    for file in $PORT_FILES; do
        [ -f "$stage/disk/$file" ] || die "the build made no $file"
    done
    check_disk
}

licenses=
. "./$recipe"

built=built-$version-$(build_key | sha256sum | cut -c1-8)
result=external/$name/$built
if [ ! -d "$result" ]; then
    # LLVM is large: keep its source and object tree on a failed/interrupted
    # build with identical inputs. Never reuse a partial install stage.
    if [ "$name" = clang ] && [ -d "$src" ] &&
        [ -f "$work/.build-key" ] && [ "$(cat "$work/.build-key")" = "$built" ]; then
        rm -rf "$stage"
    else
        rm -rf "${work:?}/"
        mkdir -p "$work"
        # Release archives contain generated build files. Preserve their mtimes
        # so make does not regenerate Autotools files with host-specific versions.
        cp -pR "$(sh tools/fetch.sh sources "$name")" "$src"
        echo "$built" > "$work/.build-key"
    fi
    mkdir -p "$stage/usr" "$stage/disk"
    cd "$work"
    port_build
    cd "$root"
    make_disk
    # Under its name only when it is complete
    mv "$stage" "$result"
    rm -rf "${work:?}/src" "${work:?}/obj" "${work:?}/shared" "${work:?}/static"
fi

# The stamp has the files of the last time: the ones of another version must not stay
if [ -f "$STAMP" ]; then
    sed 1d "$STAMP" | while IFS= read -r file; do
        rm -f "${ROOTFS:?}/${file:?}"
    done
fi
mkdir -p "$ROOTFS"
cp -R "$result/usr/." "$sdk/"
cp -R "$result/disk/." "$ROOTFS/"
{ echo "$built"; (cd "$result/disk" && find . -type f | sed 's|^\./||'); } > "$STAMP"
