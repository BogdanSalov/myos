licenses=LICENSE.md

port_build() {
    # sqlite3.c, all of it in one file, is made by programs that run on this machine
    mkdir "$work/obj"
    cd "$work/obj"
    logged configure env CC="$CC" "$src/configure" --disable-tcl
    logged amalgamation submake sqlite3.c sqlite3.h
    logged compile "$MUSL_CC" $CFLAGS -fPIC -DSQLITE_THREADSAFE=1 \
        -DSQLITE_ENABLE_FTS5 -DSQLITE_ENABLE_RTREE -DSQLITE_ENABLE_COLUMN_METADATA \
        -DSQLITE_ENABLE_MATH_FUNCTIONS -DSQLITE_ENABLE_DBSTAT_VTAB -DSQLITE_ENABLE_UNLOCK_NOTIFY \
        -c sqlite3.c -o myos.o
    mkdir -p "$stage/usr/include" "$stage/usr/lib/pkgconfig"
    "$AR" rcs "$stage/usr/lib/libsqlite3.a" myos.o
    logged link "$MUSL_CC" -shared $LDFLAGS -Wl,-soname,libsqlite3.so.0 \
        -o "$stage/usr/lib/libsqlite3.so.0" myos.o
    ln -s libsqlite3.so.0 "$stage/usr/lib/libsqlite3.so"
    cp sqlite3.h "$src/src/sqlite3ext.h" "$stage/usr/include/"
    cat > "$stage/usr/lib/pkgconfig/sqlite3.pc" <<END
Name: SQLite
Description: SQL database engine
Version: $version
Libs: -L/usr/lib -lsqlite3
Cflags: -I/usr/include
END
}
