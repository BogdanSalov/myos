#!/bin/bash
# A MyOS root partition (mounted at $1) from before /system had every program in
# /apps and most files directly in /config. Moves the user's files to their new
# directories and removes the old copies of the system's programs; tools/usb.sh
# then copies the new ones. Nothing more to do on a new drive or after the first time.
# Programs the user added to /apps stay there.
set -e
shopt -s nullglob
root=${1:?usage: migrate-root.sh root-directory}
# The WAV Player became the music player (apps/music)
for f in wavplayer wavplayer.desktop; do
    rm -f -- "$root/apps/wavplayer/$f"
done
[ ! -d "$root/apps/wavplayer" ] || rmdir -- "$root/apps/wavplayer" 2>/dev/null || true
# Git now follows the native name/name program layout. Only migrate if
# this disk contains the old port and the new build is being installed.
if [ -f build/bin/system/bin/git/git ]; then
    if [ -f "$root/system/bin/git" ]; then
        rm -f -- "$root/system/bin/git"
    fi
    if [ -f "$root/system/git/git-remote-https" ]; then
        for name in scalar git-shell git-upload-pack git-upload-archive git-receive-pack git-cvsserver; do
            rm -f -- "$root/system/bin/$name"
        done
        rm -rf -- "$root/system/git"
    fi
fi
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
