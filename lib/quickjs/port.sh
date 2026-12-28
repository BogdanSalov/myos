# Build only the upstream interpreter and its core support sources.
licenses=LICENSE

port_build() {
    mkdir -p "$work/obj" "$stage/usr/include/quickjs" "$stage/usr/lib"
    cd "$work/obj"
    for unit in quickjs dtoa libregexp libunicode cutils; do
        logged "compile-$unit" "$MUSL_CC" $CFLAGS $CPPFLAGS -fPIC -fwrapv -fno-strict-aliasing \
            -D_GNU_SOURCE "-DCONFIG_VERSION=\"$version\"" -I"$src" -c "$src/$unit.c" -o "$unit.o"
    done
    logged link "$MUSL_CC" -shared $LDFLAGS -Wl,-soname,libquickjs.so.0 \
        -o "$stage/usr/lib/libquickjs.so.0" quickjs.o dtoa.o libregexp.o libunicode.o cutils.o -lm -lpthread
    ln -s libquickjs.so.0 "$stage/usr/lib/libquickjs.so"
    logged archive "$AR" rcs "$stage/usr/lib/libquickjs.a" quickjs.o dtoa.o libregexp.o libunicode.o cutils.o
    cp "$src/quickjs.h" "$stage/usr/include/quickjs/"
}
