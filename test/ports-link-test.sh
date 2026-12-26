#!/bin/sh
# After `make browser-deps`: programs link with the headers and libraries in the sysroot
set -eu
sdk=$(realpath build/musl/sysroot/usr)
work=build/ports-link-test
mkdir -p "$work"
cat > "$work/c.c" <<'EOF'
#include <stddef.h>
#include <stdio.h>
#include <sqlite3.h>
#include <brotli/encode.h>
#include <brotli/decode.h>
#include <zstd.h>
#include <jpeglib.h>
#include <turbojpeg.h>
#include <webp/decode.h>
#include <webp/encode.h>
#include <webp/demux.h>
#include <webp/mux.h>
int main(void) {
    sqlite3 *db = 0;
    struct jpeg_error_mgr jerr;
    sqlite3_open(":memory:", &db);
    sqlite3_close(db);
    jpeg_std_error(&jerr);
    return (int)(BrotliEncoderVersion() + BrotliDecoderVersion() +
        ZSTD_versionNumber() + WebPGetDecoderVersion() + WebPGetEncoderVersion() +
        WebPGetDemuxVersion() + WebPGetMuxVersion() + tj3GetErrorCode(0));
}
EOF
build/musl/musl-clang -pie -I"$sdk/include" -L"$sdk/lib" -Wl,-rpath-link,"$sdk/lib" \
    "$work/c.c" -lsqlite3 -lbrotlienc -lbrotlidec -lzstd -ljpeg -lturbojpeg \
    -lwebp -lwebpdemux -lwebpmux -o "$work/c"
if [ -f "$sdk/include/simdutf.h" ]; then
    cat > "$work/cxx.cpp" <<'EOF'
#include <fast_float/fast_float.h>
#include <simdutf.h>
#include <zmij.h>
int main() {
    double value = 0;
    char const input[] = "1.25";
    auto result = fast_float::from_chars(input, input + 4, value);
    char out[zmij::double_buffer_size];
    auto end = zmij::write(out, sizeof(out), value);
    return end == out || result.ptr != input + 4 || !simdutf::validate_utf8(input, 4);
}
EOF
    build/musl/musl-clang++ -pie -std=c++23 -I"$sdk/include" -L"$sdk/lib" \
        -Wl,-rpath-link,"$sdk/lib" "$work/cxx.cpp" -lsimdutf -lzmij -o "$work/cxx"
fi
echo "Browser dependencies: target SDK link checks passed"
