#!/bin/sh
# Stage the configuration and assets shared by disk images, initrd and USB.
set -eu

dest=${1:?usage: stage-resources.sh destination}
assets_dir=${ASSETS_DIR-apps/shell/assets}

mkdir -p "$dest/Desktop" "$dest/config/ssl" "$dest/config/net" "$dest/config/applications" "$dest/config/firmware"
cp apps/init/init.cfg "$dest/config/init.cfg"
# Keyboard layouts (lib/libinput/keymap.c)
cp lib/libinput/keyboard.cfg "$dest/config/keyboard.cfg"
cp apps/shell/shell.cfg "$dest/config/shell.cfg"
cp apps/netd/dns.cfg "$dest/config/net/dns.cfg"
# Mozilla's CA certificates for TLS (lib/libtls)
cp lib/libtls/ca-certificates.pem "$dest/config/ssl/ca-certificates.pem"
for desktop in apps/*/*.desktop; do
    [ -f "$desktop" ] || continue
    cp "$desktop" "$dest/config/applications/"
done
cp -r kernel/drivers/net/firmware/. "$dest/config/firmware/"

if [ -n "$assets_dir" ] && [ -d "$assets_dir" ]; then
    mkdir -p "$dest/assets"
    cp -r "$assets_dir/." "$dest/assets/"
fi
