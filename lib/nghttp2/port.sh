# Library only: no nghttp, nghttpd, proxy, benchmark, or C++ dependencies.
licenses=COPYING

port_build() {
    # nghttp2 requires a working pkg-config even in library-only mode.
    # The executable runs on the host; metadata must come only from MyOS.
    pc=$(command -v pkg-config || command -v pkgconf) ||
        die "pkg-config not found: install pkgconf-pkg-config on Fedora (pkg-config on Debian)"
    "$pc" --atleast-pkgconfig-version=0.20 ||
        die "pkg-config 0.20 or newer is required"
    # The release ships generated Autotools files. Refresh their timestamps
    # in dependency order in our private source copy, even if an older cache
    # was unpacked/copied with inconsistent mtimes. No autoreconf is needed.
    touch "$src/aclocal.m4"
    touch "$src/configure" "$src/config.h.in"
    find "$src" -name Makefile.in -type f -exec touch {} +
    mkdir "$work/obj"
    cd "$work/obj"
    logged configure "$src/configure" --build="$(uname -m)-build-linux-gnu" --host="$TRIPLE" \
        CC="$MUSL_CC" CXX=false AR="$AR" NM="$NM" LD="$LD" RANLIB="$AR s" PKG_CONFIG="$pc" \
        PKG_CONFIG_PATH= PKG_CONFIG_LIBDIR="$sdk/lib/pkgconfig" PKG_CONFIG_SYSROOT_DIR="$MUSL_SYSROOT" \
        CFLAGS="$CFLAGS" CPPFLAGS="$CPPFLAGS" LDFLAGS="$LDFLAGS" LIBS= \
        --prefix=/usr --libdir=/usr/lib --enable-lib-only --disable-http3 --disable-failmalloc --without-wolfssl \
        --enable-shared --enable-static
    logged make submake -C lib
    logged install submake -C lib install DESTDIR="$stage"
}
