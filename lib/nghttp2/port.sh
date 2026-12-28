# Library only: no nghttp, nghttpd, proxy, benchmark, or C++ dependencies.
licenses=COPYING

port_build() {
    mkdir "$work/obj"
    cd "$work/obj"
    logged configure "$src/configure" --build="$(uname -m)-build-linux-gnu" --host="$TRIPLE" \
        CC="$MUSL_CC" CXX=false AR="$AR" NM="$NM" LD="$LD" RANLIB="$AR s" PKG_CONFIG=false \
        CFLAGS="$CFLAGS" CPPFLAGS="$CPPFLAGS" LDFLAGS="$LDFLAGS" LIBS= \
        --prefix=/usr --enable-lib-only --disable-http3 --disable-failmalloc \
        --enable-shared --enable-static
    logged make submake -C lib
    logged install submake -C lib install DESTDIR="$stage"
}
