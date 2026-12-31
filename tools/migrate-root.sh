#!/bin/bash
# A MyOS root partition (mounted at $1) from before /system had every program in
# /apps and most files directly in /config. Moves the user's files to their new
# directories and removes the old copies of the system's programs; tools/usb.sh
# then copies the new ones. Nothing more to do on a new drive or after the first time.
# Programs the user added to /apps stay there.
set -e
shopt -s nullglob
root=${1:?usage: migrate-root.sh root-directory}
# Firmware is a system resource, not configuration. Run independently of the
# older /apps migration: current installations no longer have /apps/core/init.
# Keep locally installed blobs; files already at the new location win.
if [ -d "$root/config/firmware" ]; then
    mkdir -p "$root/system"
    if [ ! -e "$root/system/firmware" ]; then
        mv -- "$root/config/firmware" "$root/system/firmware"
    else
        rsync -rlt --ignore-existing "$root/config/firmware/" "$root/system/firmware/"
        rm -rf -- "$root/config/firmware"
    fi
fi
# The user of the desktop was a word in init.cfg, which every update replaces. Now authd
# keeps it: the last field of the account (system/services/authd/authd.c). Without
# a chosen one it takes the first user, so only an account that is there counts
accounts=$root/config/authd/accounts
if [ -f "$root/config/init/init.cfg" ] && [ -f "$accounts" ] && ! grep -Eq ':(desktop|automatic)$' "$accounts"; then
    desktop=$(sed -n 's/^[^#]*[: ]login -a \([a-z0-9_-]*\) compositor.*/\1/p' "$root/config/init/init.cfg" | head -1)
    if [ -n "$desktop" ] && [ "$desktop" != user ] && grep -q "^$desktop:" "$accounts"; then
        echo "== The desktop stays the one of $desktop (from now on: Settings in MyOS)"
        # Nobody else reads it on ext4 either: it has the hashes of the passwords
        (umask 077; awk -F: -v OFS=: -v name="$desktop" '$1 == name { $9 = "desktop" } { print }' "$accounts" > "$accounts.new")
        sync
        mv -- "$accounts.new" "$accounts"
    fi
fi
# The WAV Player became the music player (apps/music)
for f in wavplayer wavplayer.desktop; do
    rm -f -- "$root/apps/wavplayer/$f"
done
[ ! -d "$root/apps/wavplayer" ] || rmdir -- "$root/apps/wavplayer" 2>/dev/null || true
# Removed last: an interrupted run starts again
[ -f "$root/apps/core/init" ] || exit 0
echo "== Moving programs and configuration to the new directories"

# What is already at the new place wins
move() {
    [ -e "$root/$1" ] || return 0
    mkdir -p "$(dirname "$root/$2")"
    if [ -e "$root/$2" ]; then rm -f -- "$root/$1"; else mv -- "$root/$1" "$root/$2"; fi
}

# The accounts first: without them authd would make new ones without passwords.
# They name the shell of each user
for f in accounts accounts.new; do
    if [ -f "$root/config/auth/$f" ] && [ ! -f "$root/config/authd/$f" ]; then
        mkdir -p "$root/config/authd"
        sed 's|:/apps/sh:|:/system/bin/sh:|' "$root/config/auth/$f" > "$root/config/authd/migrate.tmp"
        sync
        mv -- "$root/config/authd/migrate.tmp" "$root/config/authd/$f"
    fi
    rm -f -- "$root/config/auth/$f"
done
rm -f -- "$root/config/passwd" "$root/config/group"     # authd writes them again
for f in "$root"/config/net/*; do
    move "config/net/${f##*/}" "config/netd/${f##*/}"
done
for f in "$root"/config/fonts/*; do
    move "config/fonts/${f##*/}" "config/fontd/${f##*/}"
done
move config/init.cfg config/init/init.cfg
move config/shell.cfg config/shell/shell.cfg
move config/desktop-layout.cfg config/shell/desktop-layout.cfg
move config/keyboard.cfg config/input/keyboard.cfg
move config/ld.path config/musl/ld.path
move config/localtime config/musl/localtime

# The menu entries of the system's programs, then the ones the user added: they
# go to the directory of their program (a file /apps/x becomes /apps/x/x)
for name in files pngview procmon terminal textedit wavplayer window-demo framebuffer-demo; do
    rm -f -- "$root/config/applications/$name.desktop"
done
for program in ${MYOS_PROGRAMS:-$(find build/bin/system build/bin/apps -type f)} \
               windemo fbdemo compdemo demo mproc dhcpc; do
    name=${program##*/}
    [ ! -f "$root/apps/$name" ] || rm -- "$root/apps/$name"
    [ "$name" = init ] || rm -f -- "$root/apps/core/$name"
done
for f in "$root"/config/applications/*.desktop; do
    name=$(basename "$f" .desktop)
    if [ -f "$root/apps/$name" ]; then
        mv -- "$root/apps/$name" "$root/apps/$name.tmp"
        mkdir "$root/apps/$name"
        mv -- "$root/apps/$name.tmp" "$root/apps/$name/$name"
    fi
    move "config/applications/$name.desktop" "apps/$name/$name.desktop"
done

rm -- "$root/apps/core/init"
for dir in apps/core config/auth config/net config/fonts config/applications; do
    [ ! -d "$root/$dir" ] || rmdir -- "$root/$dir" 2>/dev/null || echo "== $dir still has other files: they stay there"
done
