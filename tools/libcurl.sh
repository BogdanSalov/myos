#!/bin/sh
# Called by lib/libcurl/build.mk. Never configure against the host libraries
# or execute the target binaries on the build machine.
set -eu

die() { echo "libcurl: $*" >&2; exit 1; }
logged() {
    log=$1
    shift
    "$@" > "$log" 2>&1 || { tail -n 40 "$log" >&2; die "failed, see $log"; }
}

# The release archive has configure, config.guess and all generated Makefiles.
# Keep the downloaded tree untouched and all intermediate files under build/.
mkdir -p "$CURL_WORK"
rm -rf "$CURL_WORK/obj" "$CURL_WORK/install" "$CURL_WORK/src"
mkdir -p "$CURL_WORK/obj" "$CURL_WORK/install"
cp -R "$CURL_SRC" "$CURL_WORK/src"
CURL_SRC=$CURL_WORK/src
# PSA belongs to the shared Mbed TLS library for the lifetime of the process.
# curl may clean up its own RNG, but must not tear down PSA used by libtls.
backend=$CURL_SRC/lib/vtls/mbedtls.c
[ "$(grep -c '^  mbedtls_psa_crypto_free();
obj=$CURL_WORK/obj
stage=$CURL_WORK/install
build=$("$CURL_SRC/config.guess")
# On a musl host the canonical triples can be equal. Use a distinct build
# vendor in that case so configure still treats MyOS as a cross target.
if [ "$("$CURL_SRC/config.sub" "$build")" = "$("$CURL_SRC/config.sub" "$CURL_HOST")" ]; then
    build=$(printf '%s\n' "$build" | sed 's/^\([^-]*\)-[^-]*-/\1-build-/')
fi

cd "$obj"
# Clang's sysroot supplies the shared zlib and Mbed TLS of MyOS. All configure
# installation paths are target paths; host SDK paths are handled separately below.
logged "$CURL_WORK/configure.log" env \
    -u CPATH -u C_INCLUDE_PATH -u CPLUS_INCLUDE_PATH -u LIBRARY_PATH \
    -u PKG_CONFIG_PATH -u PKG_CONFIG_DIR -u PKG_CONFIG_LIBDIR -u PKG_CONFIG_SYSROOT_DIR \
    CC="$MUSL_CC" AR="$AR" NM="$NM" LD="$LD" RANLIB="$AR s" \
    PKG_CONFIG=false CFLAGS="$CURL_CFLAGS -fPIC -fno-common" CPPFLAGS= \
    LDFLAGS="-Wl,-z,defs -Wl,-rpath-link,$MUSL_SYSROOT/usr/lib" LIBS= \
    "$CURL_SRC/configure" --build="$build" --host="$CURL_HOST" \
    --with-sysroot="$MUSL_SYSROOT" --prefix=/system --libdir="$MUSL_LIBDIR" \
    --bindir=/system/bin --includedir=/system/include --sysconfdir=/config/curl \
    --datarootdir=/system/share --localstatedir=/config/curl --enable-shared --enable-static --enable-symbol-hiding \
    --disable-debug --enable-werror --disable-docs --disable-manual \
    --with-mbedtls --with-zlib --with-ca-bundle=/config/ssl/ca-certificates.pem \
    --without-ca-path --without-openssl --without-gnutls --without-wolfssl \
    --without-rustls --without-brotli --without-zstd --without-libpsl \
    --without-libidn2 --without-gssapi --without-libgsasl --without-libssh2 \
    --without-libssh --without-nghttp2 --without-ngtcp2 --without-nghttp3 \
    --without-quiche --disable-ares --enable-threaded-resolver --disable-ipv6 \
    --enable-unix-sockets --disable-ldap --disable-ldaps \
    --enable-ftp --enable-telnet --enable-tftp --enable-dict --enable-rtsp \
    --enable-imap --enable-pop3 --enable-smtp --enable-gopher \
    --enable-mqtt --enable-ipfs --enable-websockets

# Fail explicitly if a required feature was not configured, rather than
# shipping a curl that silently cannot use HTTPS or compressed HTTP.
grep -q '^#define USE_MBEDTLS 1' lib/curl_config.h || die "Mbed TLS was not enabled"
grep -q '^#define CURL_HAVE_ZLIB 1' lib/curl_config.h || die "zlib was not enabled"
grep -q '^#define HAVE_GETADDRINFO 1' lib/curl_config.h || die "the system DNS resolver was not enabled"
grep -q '^#define CURL_CA_BUNDLE "/config/ssl/ca-certificates.pem"' lib/curl_config.h ||
    die "the MyOS CA bundle was not configured"

# The submake inherits no outer jobserver (like musl and FFmpeg). Keep the
# configure and compiler diagnostics, including when run through progress.sh.
unset CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH LIBRARY_PATH
unset PKG_CONFIG_PATH PKG_CONFIG_DIR PKG_CONFIG_LIBDIR PKG_CONFIG_SYSROOT_DIR
logged "$CURL_WORK/make.log" "$MAKE" -j"$CURL_JOBS" CURL_LDFLAGS_BIN=-pie
logged "$CURL_WORK/install.log" "$MAKE" install DESTDIR="$stage" CURL_LDFLAGS_BIN=-pie

lib=$stage$MUSL_LIBDIR
bin=$stage/system/bin/curl
so=$lib/libcurl.so.4
[ -f "$so" ] && [ -f "$lib/libcurl.a" ] && [ -f "$bin" ] ||
    die "the expected installed curl artifacts are missing"

# Check the ABI and that no host shared libraries slipped into the build.
# libcurl must use both existing shared dependencies.
"$READELF" -d "$so" > "$CURL_WORK/libcurl.elf"
"$READELF" -d "$bin" > "$CURL_WORK/curl.elf"
grep -q '(SONAME).*\[libcurl.so.4\]' "$CURL_WORK/libcurl.elf" || die "unexpected SONAME"
grep -q '(NEEDED).*\[libz.so.1\]' "$CURL_WORK/libcurl.elf" || die "missing zlib dependency"
grep -q '(NEEDED).*\[libmbedtls.so\]' "$CURL_WORK/libcurl.elf" || die "missing shared Mbed TLS dependency"
grep -q '(NEEDED).*\[libcurl.so.4\]' "$CURL_WORK/curl.elf" || die "curl is not dynamically linked to libcurl"
"$READELF" -l "$bin" > "$CURL_WORK/curl.program-headers"
grep -Fq "Requesting program interpreter: $MUSL_LDSO" "$CURL_WORK/curl.program-headers" ||
    die "wrong program interpreter"
for needed in $(sed -n 's/.*(NEEDED).*\[\([^]]*\)\].*/\1/p' "$CURL_WORK/libcurl.elf" "$CURL_WORK/curl.elf"); do
    case "$needed" in
        libc.so|libz.so.1|libmbedtls.so|libcurl.so.4) ;;
        *) die "unexpected shared library $needed" ;;
    esac
done
# Runtime search paths may be absent or point only to the MyOS library directory.
for runpath in $(sed -n 's/.*(\(RPATH\|RUNPATH\)).*\[\([^]]*\)\].*/\2/p' "$CURL_WORK/libcurl.elf" "$CURL_WORK/curl.elf"); do
    [ "$runpath" = "$MUSL_LIBDIR" ] || die "unexpected runtime library path $runpath"
done

# Install development files only into the sysroot. FAT has no symlinks:
# the disk gets the real library under its SONAME, plus the target program.
dev=$MUSL_SYSROOT/usr
mkdir -p "$dev/include/curl" "$dev/lib/pkgconfig" "$dev/bin"
cp "$stage/system/include/curl/"*.h "$dev/include/curl/"
cp -L "$so" "$dev/lib/libcurl.so.4"
cp "$lib/libcurl.a" "$dev/lib/libcurl.a"
ln -sf libcurl.so.4 "$dev/lib/libcurl.so"
# The target metadata keeps MyOS paths. The existing compiler SDK stores headers
# and libraries under usr/; expose MyOS aliases only inside the SDK, never on disk.
mkdir -p "$MUSL_SYSROOT/system"
ln -sfn ../usr/lib "$MUSL_SYSROOT/system/libs"
ln -sfn ../usr/include "$MUSL_SYSROOT/system/include"
cp "$lib/pkgconfig/libcurl.pc" "$dev/lib/pkgconfig/libcurl.pc"
# curl-config runs on the build host. Point its compiler flags to the SDK, not
# the host's /system or /usr; the configured target CA path stays unchanged.
sed -e "s|^prefix='/system'|prefix='$MUSL_SYSROOT/system'|" \
    -e "s|/system/libs|$MUSL_SYSROOT/system/libs|g" \
    -e "s|/system/include|$MUSL_SYSROOT/system/include|g" \
    "$stage/system/bin/curl-config" > "$dev/bin/curl-config"
chmod +x "$dev/bin/curl-config"

mkdir -p "$(dirname "$CURL_SO")" "$(dirname "$CURL_BIN")" "$(dirname "$CURL_LICENSE")"
cp -L "$so" "$CURL_SO"
cp "$bin" "$CURL_BIN"
cp "$CURL_SRC/COPYING" "$CURL_LICENSE"
 "$backend")" = 1 ] ||
    die "upstream Mbed TLS cleanup changed; review the shared PSA lifecycle"
sed -i 's/^  mbedtls_psa_crypto_free();$/  \/\* MyOS: shared PSA state lives until process exit. *\//' "$backend"
obj=$CURL_WORK/obj
stage=$CURL_WORK/install
build=$("$CURL_SRC/config.guess")
# On a musl host the canonical triples can be equal. Use a distinct build
# vendor in that case so configure still treats MyOS as a cross target.
if [ "$("$CURL_SRC/config.sub" "$build")" = "$("$CURL_SRC/config.sub" "$CURL_HOST")" ]; then
    build=$(printf '%s\n' "$build" | sed 's/^\([^-]*\)-[^-]*-/\1-build-/')
fi

cd "$obj"
# Clang's sysroot supplies zlib and the configured Mbed TLS archive. Do not
# discover host .pc files, CA paths or libraries. --exclude-libs hides the
# embedded TLS implementation from dynamic consumers (libtls.so is separate).
# Use the actual target libdir so any libtool RUNPATH points to MyOS, not /usr/lib.
logged "$CURL_WORK/configure.log" env \
    -u CPATH -u C_INCLUDE_PATH -u CPLUS_INCLUDE_PATH -u LIBRARY_PATH \
    -u PKG_CONFIG_PATH -u PKG_CONFIG_DIR -u PKG_CONFIG_LIBDIR -u PKG_CONFIG_SYSROOT_DIR \
    CC="$MUSL_CC" AR="$AR" NM="$NM" LD="$LD" RANLIB="$AR s" \
    PKG_CONFIG=false CFLAGS="$CURL_CFLAGS -fPIC -fno-common" CPPFLAGS= \
    LDFLAGS="-Wl,-z,defs -Wl,--exclude-libs,ALL" LIBS= \
    "$CURL_SRC/configure" --build="$build" --host="$CURL_HOST" \
    --with-sysroot="$MUSL_SYSROOT" --prefix=/usr --libdir="$MUSL_LIBDIR" \
    --bindir=/system/bin --enable-shared --enable-static --enable-symbol-hiding \
    --disable-debug --enable-werror --disable-docs --disable-manual \
    --with-mbedtls --with-zlib --with-ca-bundle=/config/ssl/ca-certificates.pem \
    --without-ca-path --without-openssl --without-gnutls --without-wolfssl \
    --without-rustls --without-brotli --without-zstd --without-libpsl \
    --without-libidn2 --without-gssapi --without-libgsasl --without-libssh2 \
    --without-libssh --without-nghttp2 --without-ngtcp2 --without-nghttp3 \
    --without-quiche --disable-ares --disable-threaded-resolver --disable-ipv6 \
    --disable-unix-sockets --disable-ldap --disable-ldaps --disable-rtsp \
    --disable-ftp --disable-telnet --disable-tftp --disable-dict \
    --disable-imap --disable-pop3 --disable-smtp --disable-gopher \
    --disable-mqtt --disable-ipfs --disable-websockets

# Fail explicitly if a required feature was not configured, rather than
# shipping a curl that silently cannot use HTTPS or compressed HTTP.
grep -q '^#define USE_MBEDTLS 1' lib/curl_config.h || die "Mbed TLS was not enabled"
grep -q '^#define CURL_HAVE_ZLIB 1' lib/curl_config.h || die "zlib was not enabled"
grep -q '^#define HAVE_GETADDRINFO 1' lib/curl_config.h || die "the system DNS resolver was not enabled"
grep -q '^#define CURL_CA_BUNDLE "/config/ssl/ca-certificates.pem"' lib/curl_config.h ||
    die "the MyOS CA bundle was not configured"

# The submake inherits no outer jobserver (like musl and FFmpeg). Keep the
# configure and compiler diagnostics, including when run through progress.sh.
unset CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH LIBRARY_PATH
unset PKG_CONFIG_PATH PKG_CONFIG_DIR PKG_CONFIG_LIBDIR PKG_CONFIG_SYSROOT_DIR
logged "$CURL_WORK/make.log" "$MAKE" -j"$CURL_JOBS" CURL_LDFLAGS_BIN=-pie
logged "$CURL_WORK/install.log" "$MAKE" install DESTDIR="$stage" CURL_LDFLAGS_BIN=-pie

lib=$stage$MUSL_LIBDIR
bin=$stage/system/bin/curl
so=$lib/libcurl.so.4
[ -f "$so" ] && [ -f "$lib/libcurl.a" ] && [ -f "$bin" ] ||
    die "the expected installed curl artifacts are missing"

# Check the ABI and that no host shared libraries slipped into the build.
# libcurl must use the existing zlib, but Mbed TLS is linked from the archive.
"$READELF" -d "$so" > "$CURL_WORK/libcurl.elf"
"$READELF" -d "$bin" > "$CURL_WORK/curl.elf"
grep -q '(SONAME).*\[libcurl.so.4\]' "$CURL_WORK/libcurl.elf" || die "unexpected SONAME"
grep -q '(NEEDED).*\[libz.so.1\]' "$CURL_WORK/libcurl.elf" || die "missing zlib dependency"
grep -q '(NEEDED).*\[libcurl.so.4\]' "$CURL_WORK/curl.elf" || die "curl is not dynamically linked to libcurl"
"$READELF" -l "$bin" > "$CURL_WORK/curl.program-headers"
grep -Fq "Requesting program interpreter: $MUSL_LDSO" "$CURL_WORK/curl.program-headers" ||
    die "wrong program interpreter"
for needed in $(sed -n 's/.*(NEEDED).*\[\([^]]*\)\].*/\1/p' "$CURL_WORK/libcurl.elf" "$CURL_WORK/curl.elf"); do
    case "$needed" in
        libc.so|libz.so.1|libcurl.so.4) ;;
        *) die "unexpected shared library $needed" ;;
    esac
done

# Install development files only into the sysroot. FAT has no symlinks:
# the disk gets the real library under its SONAME, plus the target program.
dev=$MUSL_SYSROOT/usr
mkdir -p "$dev/include/curl" "$dev/lib/pkgconfig" "$dev/bin"
cp "$stage/usr/include/curl/"*.h "$dev/include/curl/"
cp -L "$so" "$dev/lib/libcurl.so.4"
cp "$lib/libcurl.a" "$dev/lib/libcurl.a"
ln -sf libcurl.so.4 "$dev/lib/libcurl.so"
# libtool used the target runtime libdir; pkg-config needs /usr/lib in the
# target sysroot. curl-config is a build-host script, never an image program.
sed 's|^libdir=.*|libdir=${prefix}/lib|' "$lib/pkgconfig/libcurl.pc" > "$dev/lib/pkgconfig/libcurl.pc"
sed "s|$MUSL_LIBDIR|$dev/lib|g" "$stage/system/bin/curl-config" > "$dev/bin/curl-config"
chmod +x "$dev/bin/curl-config"

mkdir -p "$(dirname "$CURL_SO")" "$(dirname "$CURL_BIN")" "$(dirname "$CURL_LICENSE")"
cp -L "$so" "$CURL_SO"
cp "$bin" "$CURL_BIN"
cp "$CURL_SRC/COPYING" "$CURL_LICENSE"
