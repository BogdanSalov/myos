licenses=LICENSE

# Its makefile, not CMake: that one wants a C++ compiler, which MyOS doesn't always have
port_build() {
    # It adds to these two, which it can't when they are on the command line
    export CFLAGS LDFLAGS
    logged install submake -C "$src/lib" install DESTDIR="$stage" PREFIX=/usr CC="$MUSL_CC" AR="$AR" UNAME=Linux \
        CPPFLAGS_DYNLIB=-DZSTD_MULTITHREAD CPPFLAGS_STATICLIB=-DZSTD_MULTITHREAD
}
