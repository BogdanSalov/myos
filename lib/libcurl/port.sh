# tools/port.sh: curl and libcurl. Left out is what MyOS has no library for (HTTP/3,
# SSH, LDAP, public suffixes) or no network (IPv6)
licenses=COPYING

port_build() {
    # A host environment must not supply an implicit runtime library path.
    unset LD_RUN_PATH
    mkdir "$work/obj"
    cd "$work/obj"
    # --build: configure must not take MyOS for this machine and start what it compiles
    logged configure "$src/configure" --build="$(uname -m)-build-linux-gnu" --host="$TRIPLE" \
        CC="$MUSL_CC" AR="$AR" NM="$NM" LD="$LD" RANLIB="$AR s" PKG_CONFIG=false \
        CFLAGS="$CFLAGS" CPPFLAGS="$CPPFLAGS" LDFLAGS="$LDFLAGS" LIBS= \
        --prefix=/usr --disable-docs --disable-manual \
        --with-mbedtls --with-zlib --with-ca-bundle=/config/ssl/ca-certificates.pem --without-ca-path \
        --with-brotli="$sdk" --with-zstd="$sdk" --without-libpsl --without-libidn2 --without-gssapi \
        --without-libgsasl --without-libssh2 --without-libssh --with-nghttp2="$sdk" --without-ngtcp2 \
        --without-nghttp3 --without-quiche --disable-ldap --disable-ldaps --disable-ipv6 \
        --enable-threaded-resolver --enable-websockets
    # Libtool hardcodes dependency library directories into linked programs
    # (including SDK paths from installed .la files). MyOS resolves SONAMEs
    # through its own loader; neither build paths nor /usr/lib belong in ELF
    # RPATH/RUNPATH. Change only the generated private libtool script.
    sed -i -e 's/^hardcode_libdir_flag_spec=.*/hardcode_libdir_flag_spec=""/' \
        -e 's/^hardcode_libdir_flag_spec_ld=.*/hardcode_libdir_flag_spec_ld=""/' \
        -e 's/^runpath_var=.*/runpath_var=""/' libtool
    logged make submake CURL_LDFLAGS_BIN=-pie
    logged install submake install DESTDIR="$stage"
    check_needed "$stage/usr/lib/libcurl.so.4" libmbedtls.so libz.so.1 libnghttp2.so.14 libbrotlidec.so.1 libzstd.so.1
    check_needed "$stage/usr/bin/curl" libcurl.so.4
    mkdir -p "$stage/disk/system/bin"
    mv "$stage/usr/bin/curl" "$stage/disk/system/bin/"
    # curl-config would give paths of this machine: programs use libcurl.pc
    rm -r "$stage/usr/bin"
}
