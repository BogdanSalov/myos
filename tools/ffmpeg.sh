#!/bin/sh
# FFmpeg for MyOS: the release of third_party/sources.cfg (tools/fetch.sh), built
# against the musl and zlib of MyOS. Called by lib/ffmpeg/build.mk.
#   tools/ffmpeg.sh build    download and build, each only when it is needed
#   tools/ffmpeg.sh sysroot  headers and libraries for the programs that use them
# Every build has its own directory in external/ffmpeg, outside build/, so `make clean`
# leaves it and going back to another version or set needs no compiler:
#   <version>-<set>-<sum of build_key>/usr    what `make install` gave
#   <version>-<set>-<sum of build_key>/disk   the files for the disks of MyOS
#   current                                   the name of the one to use
# Variables from lib/ffmpeg/build.mk: FFMPEG_DIR FFMPEG_WORK MUSL_SYSROOT MUSL_CC
# MUSL_LIBDIR CC AR NM READELF OPT_CFLAGS FFMPEG_SET
set -eu

die() { echo "ffmpeg: $*" >&2; exit 1; }

# --disable-autodetect: the libraries of the build machine are not the ones of MyOS.
# No --enable-gpl: LGPL 2.1+. The assembly is for every CPU, chosen at run time (AVX
# only when the kernel says it saves those registers)
options="--prefix=/usr --libdir=/usr/lib --shlibdir=/usr/lib
    --enable-cross-compile --target-os=linux --arch=x86_64
    --enable-shared --disable-static --enable-pic
    --disable-autodetect --enable-zlib --enable-pthreads
    --disable-doc --disable-debug --optflags=$OPT_CFLAGS"

# FFMPEG_SET=play: what the video and audio files people have are made of. No AV1:
# FFmpeg's own decoder of it only drives video cards. The few encoders, muxers and
# filters are what the ffmpeg command needs to decode a file, check and time it
decoders="h264 hevc vp8 vp9 mpeg1video mpeg2video mpeg4 msmpeg4v3 h263 flv theora mjpeg png
    aac aac_latm mp3 mp3float mp2 opus vorbis flac alac ac3 eac3 dca
    pcm_s16le pcm_s16be pcm_s24le pcm_s24be pcm_s32le pcm_s32be pcm_u8 pcm_s8 pcm_f32le
    pcm_f32be pcm_f64le pcm_alaw pcm_mulaw pcm_bluray pcm_dvd
    subrip srt ass ssa movtext webvtt pgssub dvdsub dvbsub"
demuxers="mov matroska avi mpegts mpegps mpegvideo flv ogg mp3 aac ac3 eac3 dts flac wav
    m4v h264 hevc srt ass webvtt"
parsers="h264 hevc vp8 vp9 mpegvideo mpeg4video h263 mjpeg png aac aac_latm mpegaudio opus
    vorbis flac ac3 dca dvbsub dvdsub"
protocols="file pipe fd http tcp"
encoders="wrapped_avframe rawvideo pcm_s16le"
muxers="null framecrc rawvideo wav"
filters="scale format aresample aformat volume"

# option prefix, names
enable() {
    kind=$1
    shift
    for component in "$@"; do
        options="$options --enable-$kind=$component"
    done
}

case "$FFMPEG_SET" in
    play)
        # Assembly: SSE and AVX2. Not what few PCs have (AVX-512, the old sets of AMD)
        options="$options --disable-everything --disable-avdevice
            --disable-avx512 --disable-avx512icl --disable-amd3dnow --disable-xop --disable-fma4"
        enable decoder $decoders
        enable demuxer $demuxers
        enable parser $parsers
        enable protocol $protocols
        enable encoder $encoders
        enable muxer $muxers
        enable filter $filters ;;
    # Everything FFmpeg has of its own
    full) ;;
    *) die "FFMPEG_SET must be play or full, not $FFMPEG_SET" ;;
esac

# The compiler is not part of it: a new clang is no reason to build again
build_key() {
    sh tools/fetch.sh key ffmpeg
    echo "musl $(sh tools/fetch.sh version musl), $MUSL_LIBDIR"
    echo $options
}

# A step with its output in a log; the end of the log when it fails
logged() {
    log=$1
    shift
    "$@" > "$log" 2>&1 || { tail -n 30 "$log" >&2; die "failed, see $log"; }
}

# FAT has no links: only the libraries themselves, under the names programs ask for
make_disk() {
    mkdir -p "$1/disk$MUSL_LIBDIR" "$1/disk/system/bin"
    for lib in "$1"/usr/lib/lib*.so; do
        soname=$("$READELF" -d "$lib" | sed -n 's/.*(SONAME).*\[\(.*\)\]/\1/p')
        [ -n "$soname" ] || die "$lib has no SONAME"
        cp -L "$lib" "$1/disk$MUSL_LIBDIR/$soname"
    done
    cp "$1"/usr/bin/* "$1/disk/system/bin/"
}

build() {
    version=$(sh tools/fetch.sh version ffmpeg)
    name=$version-$FFMPEG_SET-$(build_key | sha256sum | cut -c1-8)
    result=$FFMPEG_DIR/$name
    if [ -d "$result" ]; then
        echo "== FFmpeg $version ($FFMPEG_SET) is already built"
    else
        for tool in nasm xz; do
            command -v $tool >/dev/null || die "$tool not found"
        done
        root=$PWD
        # Its own directory for every build: an interrupted one goes on from there
        work=$root/$FFMPEG_WORK/$name
        mkdir -p "$work/obj"
        sh tools/fetch.sh unpack ffmpeg "$root/$FFMPEG_WORK/src-$version"
        cc=$root/$MUSL_CC

        echo "== Configuring FFmpeg $version ($FFMPEG_SET)"
        cd "$work/obj"
        # -pie like the other programs of MyOS
        [ -f configured ] || logged "$work/configure.log" "../../src-$version/configure" $options \
            --cc="$cc" --ld="$cc" --ar="$AR" --nm="$NM" --ranlib="$AR s" --disable-stripping \
            --host-cc="$CC" --pkg-config=false \
            --extra-ldflags="-s -Wl,-z,noexecstack" --extra-ldexeflags=-pie
        touch configured
        # Its make prints a line for each file: the dry run says how many there will be
        steps=$(make -n 2>/dev/null | grep -c '^printf ') || true
        echo "== Building FFmpeg $version ($FFMPEG_SET), log $FFMPEG_WORK/$name/make.log"
        log=$work/make.log
        bash "$root/tools/progress.sh" --lines "${steps:-1}" "$log" \
            make -j"$(nproc 2>/dev/null || echo 2)" || { tail -n 30 "$log" >&2; die "failed, see $log"; }
        logged "$work/install.log" make install DESTDIR="$work/install"
        cd "$root"
        make_disk "$work/install"
        # Under its name only when it is complete
        mkdir -p "$FFMPEG_DIR"
        mv "$work/install" "$result"
        echo "== FFmpeg $version ($FFMPEG_SET) is built"
    fi
    # Its date says when the disks need another one
    [ "$(cat "$FFMPEG_DIR/current" 2>/dev/null)" = "$name" ] || echo "$name" > "$FFMPEG_DIR/current"
}

sysroot() {
    result=$FFMPEG_DIR/$(cat "$FFMPEG_DIR/current")
    cp -R "$result/usr/include/." "$MUSL_SYSROOT/usr/include/"
    cp -R "$result/usr/lib/." "$MUSL_SYSROOT/usr/lib/"
}

case "${1-}" in
    build)   build ;;
    sysroot) sysroot ;;
    *)       die "usage: tools/ffmpeg.sh build|sysroot" ;;
esac
