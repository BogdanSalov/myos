licenses=LICENSE

# Its makefile has no shared library and always runs its tests
port_build() {
    mkdir -p "$stage/usr/include" "$stage/usr/lib/pkgconfig" "$work/obj"
    for unit in blocksort huffman crctable randtable compress decompress bzlib; do
        logged "$unit" "$MUSL_CC" $CFLAGS -fPIC -D_FILE_OFFSET_BITS=64 -c "$src/$unit.c" -o "$work/obj/$unit.o"
    done
    "$AR" rcs "$stage/usr/lib/libbz2.a" "$work"/obj/*.o
    logged link "$MUSL_CC" -shared $LDFLAGS -Wl,-soname,libbz2.so.1.0 \
        -o "$stage/usr/lib/libbz2.so.1.0" "$work"/obj/*.o
    ln -s libbz2.so.1.0 "$stage/usr/lib/libbz2.so"
    cp "$src/bzlib.h" "$stage/usr/include/"
    cat > "$stage/usr/lib/pkgconfig/bzip2.pc" <<END
Name: bzip2
Description: Block-sorting compression library
Version: $version
Libs: -L/usr/lib -lbz2
Cflags: -I/usr/include
END
}
