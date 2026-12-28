licenses=COPYING
port_build() {
    # The CMake build does not assign an ELF SONAME; use upstream's stable ABI 0.
    printf '\nset_target_properties(harfbuzz PROPERTIES SOVERSION 0)\n' >> "$src/CMakeLists.txt"
    cmake_port shared "$src" -DHB_HAVE_FREETYPE=ON -DHB_BUILD_UTILS=OFF \
        -DHB_BUILD_SUBSET=OFF -DHB_BUILD_RASTER=OFF -DHB_BUILD_VECTOR=OFF -DHB_BUILD_GPU=OFF \
        -DHB_HAVE_GLIB=OFF -DHB_HAVE_ICU=OFF -DHB_HAVE_GRAPHITE2=OFF
    check_needed "$stage/usr/lib/libharfbuzz.so.0" libfreetype.so.6
}
