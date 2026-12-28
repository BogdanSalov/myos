licenses=COPYING
port_build() {
    # Upstream defaults to enabling a C++ compiler even for the C-only API.
    sed -i 's/^PROJECT(GD)$/PROJECT(GD LANGUAGES C)/' "$src/CMakeLists.txt"
    cmake_port shared "$src" -DENABLE_CPP=OFF -DBUILD_TEST=OFF -DBUILD_STATIC_LIBS=ON \
        -DENABLE_PNG=ON -DENABLE_JPEG=ON -DENABLE_WEBP=ON -DENABLE_GD_FORMATS=OFF \
        -DENABLE_FREETYPE=OFF -DENABLE_FONTCONFIG=OFF -DENABLE_TIFF=OFF \
        -DENABLE_AVIF=OFF -DENABLE_HEIF=OFF -DENABLE_XPM=OFF -DENABLE_ICONV=OFF
    check_needed "$stage/usr/lib/libgd.so.3" libpng16.so.16 libjpeg.so.62 libwebp.so.7
}
