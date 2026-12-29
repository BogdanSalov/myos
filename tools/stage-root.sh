#!/bin/sh
# Stage the root partition shared by disk images and USB drives: programs,
# libraries, configuration and assets. Run from the repository root after a build.
#
# /system/{core,services,drivers,bin,tests,libs}  the system (apps/build.mk)
# /apps/<name>                            a program with windows and its .desktop file
# /config/<name>                          the files of the program <name>; shared ones:
#                                         input, ssl, firmware, musl
set -eu

dest=${1:?usage: stage-root.sh destination}
assets_dir=${ASSETS_DIR-system/core/shell/assets}
rootfs=${ROOTFS-build/rootfs}

# file, its path on the disk
stage() {
    mkdir -p "$(dirname "$dest/$2")"
    cp "$1" "$dest/$2"
}

# build/bin/system/bin/ls -> /system/bin/ls
for program in ${MYOS_PROGRAMS-$(find build/bin/system build/bin/apps -type f)}; do
    stage "$program" "${program#build/bin/}"
done
# Only of the programs that are there: the video player needs FFmpeg (apps/video/build.mk)
# The program has the name of its directory, the .desktop may have another one (term/terminal.desktop)
for desktop in apps/*/*.desktop; do
    app=${desktop%/*}
    if [ -f "$dest/$app/${app##*/}" ]; then
        stage "$desktop" "$desktop"
    fi
done

# Which devices each driver in user space is for (system/services/devmgr)
for manifest in system/drivers/*/*.drv; do
    stage "$manifest" "$manifest"
done

# musl's dynamic linker and the shared libraries (lib/musl/build.mk): /system/libs
if [ -d "$rootfs" ]; then
    cp -r "$rootfs/." "$dest/"
fi

# FFmpeg, once `make ffmpeg` has built it (lib/ffmpeg/build.mk)
if [ -n "${FFMPEG_DISK-}" ]; then
    cp -r "$FFMPEG_DISK/." "$dest/"
fi

stage system/core/init/init.cfg config/init/init.cfg
stage system/core/shell/shell.cfg config/shell/shell.cfg
stage system/services/netd/dns.cfg config/netd/dns.cfg
stage system/services/netd/online.cfg config/netd/online.cfg
# Keyboard layouts (lib/libinput/keymap.c)
stage lib/libinput/keyboard.cfg config/input/keyboard.cfg
# Mozilla's CA certificates for TLS (lib/libtls)
stage lib/libtls/ca-certificates.pem config/ssl/ca-certificates.pem
mkdir -p "$dest/config/firmware"
cp -r kernel/drivers/net/firmware/. "$dest/config/firmware/"
# Optional AMD microcode, supplied separately from the driver source.
for fw in kernel/drivers/video/amd/firmware/blobs/amdgpu/*.bin; do
    [ -f "$fw" ] || continue
    stage "$fw" "config/firmware/amdgpu/${fw##*/}"
done

if [ -n "$assets_dir" ] && [ -d "$assets_dir" ]; then
    mkdir -p "$dest/assets"
    cp -r "$assets_dir/." "$dest/assets/"
fi

# Shared UI icon theme, independent of shell wallpaper assets.
sh tools/stage-icons.sh "$dest/assets/icons/tabler"
